"""Render standalone C-ABI extension Lua bridges from the SDK IDL."""

from __future__ import annotations

import json
import re
from typing import Any

CPP_NAME = re.compile(r"(?:[A-Za-z_]\w*::)*[A-Za-z_]\w*")
CPP_FIELD = re.compile(r"[A-Za-z_]\w*(?:\.[A-Za-z_]\w*)*")
CPP_EXPR_REF = re.compile(r"&?(?:[A-Za-z_]\w*::)*[A-Za-z_]\w*(?:\(\))?(?:(?:->|\.)[A-Za-z_]\w*(?:\(\))?)*")

EXT_TIERS = {
    "standard": "ARK_LUA_TIER_STANDARD",
    "offline": "ARK_LUA_TIER_OFFLINE_ONLY",
    "privileged": "ARK_LUA_TIER_PRIVILEGED",
}
EXT_THREADS = {
    "any": "ARK_LUA_THREAD_ANY",
    "main_gl": "ARK_LUA_THREAD_MAIN_GL",
}
EXT_STABILITIES = {
    "stable": "ARK_LUA_STABILITY_STABLE",
    "experimental": "ARK_LUA_STABILITY_EXPERIMENTAL",
    "deprecated": "ARK_LUA_STABILITY_DEPRECATED",
}

INTEGER_ARGS = {
    "integer": "int64_t",
    "int": "int",
    "i32": "int32_t",
    "u16": "uint16_t",
    "u32": "uint32_t",
    "i64": "int64_t",
    "u64": "uint64_t",
    "size": "size_t",
    "handle": "uint64_t",
}
NUMBER_ARGS = {"number": "double", "float": "float", "double": "double"}
SCALAR_RESULTS = {"bool", "integer", "number", "cstr", "string", "c_string"}


def _cpp_string(value: str | None) -> str:
    return "nullptr" if value is None else json.dumps(value, ensure_ascii=False)


def _cpp_literal(value: object) -> str:
    if isinstance(value, str) and value.startswith("cpp:"):
        token = value[4:]
        if not (CPP_NAME.fullmatch(token) or re.fullmatch(r"-?\d+\.\d+f", token)):
            raise ValueError(f"invalid C++ constant {token!r}")
        return token
    return json.dumps(value, ensure_ascii=False) if value is not None else "nullptr"


def _cpp_float_literal(value: object) -> str:
    if isinstance(value, str) and value.startswith("cpp:"):
        return _cpp_literal(value)
    return f"static_cast<float>({_cpp_literal(value)})"


def _field_expr(base: str, member: str) -> str:
    if member == "self":
        return base
    if not CPP_FIELD.fullmatch(member):
        raise ValueError(f"invalid C++ field expression {member!r}")
    return f"{base}.{member}"


IDL_BRIDGE_HELPERS = """\
namespace idl_bridge {

inline ArkValue make_nil() noexcept {
    ArkValue v{};
    v.type = ARK_VAL_NIL;
    return v;
}

inline ArkValue make_bool(bool b) noexcept {
    ArkValue v{};
    v.type = ARK_VAL_BOOL;
    v.bool_val = b;
    return v;
}

inline ArkValue make_int(int64_t i) noexcept {
    ArkValue v{};
    v.type = ARK_VAL_INT;
    v.int_val = i;
    v.num_val = static_cast<double>(i);
    return v;
}

inline ArkValue make_num(double d) noexcept {
    ArkValue v{};
    v.type = ARK_VAL_NUMBER;
    v.num_val = d;
    return v;
}

inline ArkValue make_str(std::string_view sv) noexcept {
    ArkValue v{};
    v.type = ARK_VAL_STRING;
    v.str_val = ArkStringView{sv.data() ? sv.data() : "", sv.size()};
    return v;
}

inline ArkValue make_table(ArkLuaTableHandle h) noexcept {
    ArkValue v{};
    v.type = ARK_VAL_TABLE;
    v.table_handle = h;
    return v;
}

inline void push_val(const ArkHostLuaBridgeAPI* lua, ArkLuaCallContext* call, const ArkValue& v) {
    (void)lua->lua_push_result(call, &v);
}

inline void push_nil(const ArkHostLuaBridgeAPI* lua, ArkLuaCallContext* call) {
    push_val(lua, call, make_nil());
}

inline void push_bool(const ArkHostLuaBridgeAPI* lua, ArkLuaCallContext* call, bool b) {
    push_val(lua, call, make_bool(b));
}

inline void push_int(const ArkHostLuaBridgeAPI* lua, ArkLuaCallContext* call, int64_t i) {
    push_val(lua, call, make_int(i));
}

inline void push_num(const ArkHostLuaBridgeAPI* lua, ArkLuaCallContext* call, double d) {
    push_val(lua, call, make_num(d));
}

inline void push_str(const ArkHostLuaBridgeAPI* lua, ArkLuaCallContext* call, std::string_view sv) {
    push_val(lua, call, make_str(sv));
}

inline void push_table(const ArkHostLuaBridgeAPI* lua, ArkLuaCallContext* call, ArkLuaTableHandle h) {
    push_val(lua, call, make_table(h));
}

inline void push_mutation_status(const ArkHostLuaBridgeAPI* lua, ArkLuaCallContext* call, bool ok, std::string_view err) {
    push_bool(lua, call, ok);
    if (!ok) {
        push_str(lua, call, err);
    }
}

inline void set_field_bool(const ArkHostLuaBridgeAPI* lua, ArkLuaCallContext* call, ArkLuaTableHandle t, const char* k, bool v) {
    const ArkValue av = make_bool(v);
    (void)lua->lua_table_set_field(call, t, k, &av);
}

inline void set_field_int(const ArkHostLuaBridgeAPI* lua, ArkLuaCallContext* call, ArkLuaTableHandle t, const char* k, int64_t v) {
    const ArkValue av = make_int(v);
    (void)lua->lua_table_set_field(call, t, k, &av);
}

inline void set_field_num(const ArkHostLuaBridgeAPI* lua, ArkLuaCallContext* call, ArkLuaTableHandle t, const char* k, double v) {
    const ArkValue av = make_num(v);
    (void)lua->lua_table_set_field(call, t, k, &av);
}

inline void set_field_str(const ArkHostLuaBridgeAPI* lua, ArkLuaCallContext* call, ArkLuaTableHandle t, const char* k, std::string_view v) {
    const ArkValue av = make_str(v);
    (void)lua->lua_table_set_field(call, t, k, &av);
}

inline void set_field_table(const ArkHostLuaBridgeAPI* lua, ArkLuaCallContext* call, ArkLuaTableHandle t, const char* k, ArkLuaTableHandle child) {
    const ArkValue av = make_table(child);
    (void)lua->lua_table_set_field(call, t, k, &av);
}

inline std::string field_string(const ArkHostLuaBridgeAPI* lua, ArkLuaCallContext* call, ArkLuaTableHandle t, const char* k, const char* def = "") {
    ArkValue v{};
    if (lua->lua_table_get_field(call, t, k, &v) && v.type == ARK_VAL_STRING && v.str_val.data) {
        return std::string(v.str_val.data, v.str_val.length);
    }
    return def ? std::string(def) : std::string{};
}

inline bool field_string_opt(const ArkHostLuaBridgeAPI* lua, ArkLuaCallContext* call, ArkLuaTableHandle t, const char* k, std::string& out) {
    ArkValue v{};
    if (lua->lua_table_get_field(call, t, k, &v) && v.type == ARK_VAL_STRING && v.str_val.data) {
        out.assign(v.str_val.data, v.str_val.length);
        return true;
    }
    return false;
}

inline bool field_bool(const ArkHostLuaBridgeAPI* lua, ArkLuaCallContext* call, ArkLuaTableHandle t, const char* k, bool def = false) {
    ArkValue v{};
    if (!lua->lua_table_get_field(call, t, k, &v) || v.type == ARK_VAL_NIL) return def;
    if (v.type == ARK_VAL_BOOL) return v.bool_val;
    return true;
}

inline int32_t field_int(const ArkHostLuaBridgeAPI* lua, ArkLuaCallContext* call, ArkLuaTableHandle t, const char* k, int32_t def = 0) {
    ArkValue v{};
    if (!lua->lua_table_get_field(call, t, k, &v)) return def;
    if (v.type == ARK_VAL_INT) return static_cast<int32_t>(v.int_val);
    if (v.type == ARK_VAL_NUMBER && std::isfinite(v.num_val)) return static_cast<int32_t>(v.num_val);
    return def;
}

inline int64_t field_i64(const ArkHostLuaBridgeAPI* lua, ArkLuaCallContext* call, ArkLuaTableHandle t, const char* k, int64_t def = 0) {
    ArkValue v{};
    if (!lua->lua_table_get_field(call, t, k, &v)) return def;
    if (v.type == ARK_VAL_INT) return v.int_val;
    if (v.type == ARK_VAL_NUMBER && std::isfinite(v.num_val)) return static_cast<int64_t>(v.num_val);
    return def;
}

inline uint64_t field_u64(const ArkHostLuaBridgeAPI* lua, ArkLuaCallContext* call, ArkLuaTableHandle t, const char* k, uint64_t def = 0) {
    ArkValue v{};
    if (!lua->lua_table_get_field(call, t, k, &v)) return def;
    if (v.type == ARK_VAL_INT) return static_cast<uint64_t>(v.int_val);
    if (v.type == ARK_VAL_NUMBER && std::isfinite(v.num_val)) return static_cast<uint64_t>(v.num_val);
    return def;
}

inline float field_float(const ArkHostLuaBridgeAPI* lua, ArkLuaCallContext* call, ArkLuaTableHandle t, const char* k, float def = 0.0f) {
    ArkValue v{};
    if (!lua->lua_table_get_field(call, t, k, &v)) return def;
    if (v.type == ARK_VAL_NUMBER && std::isfinite(v.num_val)) return static_cast<float>(v.num_val);
    if (v.type == ARK_VAL_INT) return static_cast<float>(v.int_val);
    return def;
}

inline float field_raw_float(const ArkHostLuaBridgeAPI* lua, ArkLuaCallContext* call, ArkLuaTableHandle t, const char* k, float def = 0.0f) {
    ArkValue v{};
    if (!lua->lua_table_get_field(call, t, k, &v)) return def;
    if (v.type == ARK_VAL_NUMBER) return static_cast<float>(v.num_val);
    if (v.type == ARK_VAL_INT) return static_cast<float>(v.int_val);
    return def;
}

inline double field_double(const ArkHostLuaBridgeAPI* lua, ArkLuaCallContext* call, ArkLuaTableHandle t, const char* k, double def = 0.0) {
    ArkValue v{};
    if (!lua->lua_table_get_field(call, t, k, &v)) return def;
    if (v.type == ARK_VAL_NUMBER && std::isfinite(v.num_val)) return v.num_val;
    if (v.type == ARK_VAL_INT) return static_cast<double>(v.int_val);
    return def;
}

inline uint8_t field_byte(const ArkHostLuaBridgeAPI* lua, ArkLuaCallContext* call, ArkLuaTableHandle t, const char* k, uint8_t def = 255) {
    const int32_t raw = field_int(lua, call, t, k, static_cast<int32_t>(def));
    return static_cast<uint8_t>(std::clamp<int32_t>(raw, 0, 255));
}

inline std::vector<std::string> field_string_array(const ArkHostLuaBridgeAPI* lua, ArkLuaCallContext* call,
                                                   ArkLuaTableHandle t, const char* k, bool skip_empty = false) {
    std::vector<std::string> out;
    ArkValue arr{};
    if (!lua->lua_table_get_field(call, t, k, &arr) || arr.type != ARK_VAL_TABLE) return out;
    const size_t n = lua->lua_table_length(call, arr.table_handle);
    out.reserve(n);
    for (size_t i = 1; i <= n; ++i) {
        ArkValue elem{};
        if (lua->lua_table_get_index(call, arr.table_handle, static_cast<int64_t>(i), &elem) &&
            elem.type == ARK_VAL_STRING && elem.str_val.data && (!skip_empty || elem.str_val.length > 0)) {
            out.emplace_back(elem.str_val.data, elem.str_val.length);
        }
    }
    return out;
}

inline std::unordered_map<std::string, std::string> field_string_map(const ArkHostLuaBridgeAPI* lua, ArkLuaCallContext* call,
                                                                     ArkLuaTableHandle t, const char* k,
                                                                     bool coerce_scalars = false) {
    std::unordered_map<std::string, std::string> out;
    ArkValue mv{};
    if (!lua->lua_table_get_field(call, t, k, &mv) || mv.type != ARK_VAL_TABLE || !lua->lua_table_foreach) {
        return out;
    }
    struct Ctx {
        std::unordered_map<std::string, std::string>* out;
        bool coerce;
    } ctx{&out, coerce_scalars};
    (void)lua->lua_table_foreach(
        call, mv.table_handle,
        [](ArkLuaCallContext*, const ArkValue* key, const ArkValue* val, void* ud) -> bool {
            if (!key || !val || key->type != ARK_VAL_STRING || !key->str_val.data) return true;
            auto* c = static_cast<Ctx*>(ud);
            if (val->type == ARK_VAL_STRING && val->str_val.data) {
                (*c->out)[std::string(key->str_val.data, key->str_val.length)] =
                    std::string(val->str_val.data, val->str_val.length);
            } else if (c->coerce) {
                std::string s;
                if (val->type == ARK_VAL_INT) s = std::to_string(val->int_val);
                else if (val->type == ARK_VAL_NUMBER) s = std::to_string(val->num_val);
                else if (val->type == ARK_VAL_BOOL) s = val->bool_val ? "true" : "false";
                (*c->out)[std::string(key->str_val.data, key->str_val.length)] = std::move(s);
            }
            return true;
        },
        &ctx);
    return out;
}

inline ArkLuaTableHandle encode_string_array(const ArkHostLuaBridgeAPI* lua, ArkLuaCallContext* call,
                                             const std::vector<std::string>& items) {
    const ArkLuaTableHandle arr = lua->lua_create_table(call, items.size(), 0);
    if (arr == ARK_INVALID_LUA_TABLE_HANDLE) return arr;
    for (size_t i = 0; i < items.size(); ++i) {
        const ArkValue v = make_str(items[i]);
        (void)lua->lua_table_set_index(call, arr, static_cast<int64_t>(i + 1), &v);
    }
    return arr;
}

inline ArkLuaTableHandle encode_string_map(const ArkHostLuaBridgeAPI* lua, ArkLuaCallContext* call,
                                           const std::unordered_map<std::string, std::string>& m) {
    const ArkLuaTableHandle t = lua->lua_create_table(call, 0, m.size());
    if (t == ARK_INVALID_LUA_TABLE_HANDLE) return t;
    for (const auto& [k, v] : m) {
        set_field_str(lua, call, t, k.c_str(), v);
    }
    return t;
}

inline bool arg_to_bool(const ArkValue* args, size_t argc, size_t idx, bool def = false) noexcept {
    if (!args || idx >= argc || args[idx].type == ARK_VAL_NIL) return def;
    if (args[idx].type == ARK_VAL_BOOL) return args[idx].bool_val;
    return true;
}

inline bool check_string_arg(const ArkHostLuaBridgeAPI* lua, ArkLuaCallContext* call,
                             const ArkValue* args, size_t argc, size_t idx, std::string_view& out) {
    if (!args || idx >= argc || args[idx].type != ARK_VAL_STRING || !args[idx].str_val.data) {
        lua->lua_set_error(call, "bad argument (string expected)");
        return false;
    }
    out = std::string_view(args[idx].str_val.data, args[idx].str_val.length);
    return true;
}

inline std::string_view opt_string_arg(const ArkValue* args, size_t argc, size_t idx, std::string_view def = {}) noexcept {
    if (!args || idx >= argc || args[idx].type == ARK_VAL_NIL) return def;
    if (args[idx].type == ARK_VAL_STRING && args[idx].str_val.data) {
        return std::string_view(args[idx].str_val.data, args[idx].str_val.length);
    }
    return def;
}

inline bool nil_or_string_arg(const ArkHostLuaBridgeAPI* lua, ArkLuaCallContext* call,
                              const ArkValue* args, size_t argc, size_t idx, std::string_view& out) {
    out = {};
    if (!args || idx >= argc || args[idx].type == ARK_VAL_NIL) return true;
    return check_string_arg(lua, call, args, argc, idx, out);
}

inline bool check_int_arg(const ArkHostLuaBridgeAPI* lua, ArkLuaCallContext* call,
                          const ArkValue* args, size_t argc, size_t idx, int64_t& out) {
    if (!args || idx >= argc) {
        lua->lua_set_error(call, "bad argument (integer expected)");
        return false;
    }
    if (args[idx].type == ARK_VAL_INT) {
        out = args[idx].int_val;
        return true;
    }
    if (args[idx].type == ARK_VAL_NUMBER && std::isfinite(args[idx].num_val)) {
        out = static_cast<int64_t>(args[idx].num_val);
        return true;
    }
    lua->lua_set_error(call, "bad argument (integer expected)");
    return false;
}

inline int64_t opt_int_arg(const ArkValue* args, size_t argc, size_t idx, int64_t def) noexcept {
    if (!args || idx >= argc || args[idx].type == ARK_VAL_NIL) return def;
    if (args[idx].type == ARK_VAL_INT) return args[idx].int_val;
    if (args[idx].type == ARK_VAL_NUMBER && std::isfinite(args[idx].num_val)) {
        return static_cast<int64_t>(args[idx].num_val);
    }
    return def;
}

inline bool opt_int_checked_arg(const ArkHostLuaBridgeAPI* lua, ArkLuaCallContext* call,
                                const ArkValue* args, size_t argc, size_t idx, int64_t def, int64_t& out) {
    out = def;
    if (!args || idx >= argc || args[idx].type == ARK_VAL_NIL) return true;
    return check_int_arg(lua, call, args, argc, idx, out);
}

inline bool check_num_arg(const ArkHostLuaBridgeAPI* lua, ArkLuaCallContext* call,
                          const ArkValue* args, size_t argc, size_t idx, double& out) {
    if (!args || idx >= argc) {
        lua->lua_set_error(call, "bad argument (number expected)");
        return false;
    }
    if (args[idx].type == ARK_VAL_NUMBER) {
        out = args[idx].num_val;
        return true;
    }
    if (args[idx].type == ARK_VAL_INT) {
        out = static_cast<double>(args[idx].int_val);
        return true;
    }
    lua->lua_set_error(call, "bad argument (number expected)");
    return false;
}

inline double opt_num_arg(const ArkValue* args, size_t argc, size_t idx, double def) noexcept {
    if (!args || idx >= argc || args[idx].type == ARK_VAL_NIL) return def;
    if (args[idx].type == ARK_VAL_NUMBER) return args[idx].num_val;
    if (args[idx].type == ARK_VAL_INT) return static_cast<double>(args[idx].int_val);
    return def;
}

inline bool check_table_arg(const ArkHostLuaBridgeAPI* lua, ArkLuaCallContext* call,
                            const ArkValue* args, size_t argc, size_t idx, ArkLuaTableHandle& out) {
    if (!args || idx >= argc || args[idx].type != ARK_VAL_TABLE) {
        lua->lua_set_error(call, "bad argument (table expected)");
        return false;
    }
    out = args[idx].table_handle;
    return true;
}

inline bool check_fn_arg(const ArkHostLuaBridgeAPI* lua, ArkLuaCallContext* call,
                         const ArkValue* args, size_t argc, size_t idx, ArkLuaCallbackRef& out) {
    if (!args || idx >= argc || args[idx].type != ARK_VAL_CALLBACK ||
        args[idx].callback_ref == ARK_INVALID_LUA_CALLBACK_REF) {
        lua->lua_set_error(call, "bad argument (function expected)");
        return false;
    }
    out = args[idx].callback_ref;
    return true;
}

inline std::string_view mod_id_sv(const char* caller_mod_id) noexcept {
    return caller_mod_id ? std::string_view(caller_mod_id) : std::string_view{};
}

inline std::string_view owner_or_unknown_sv(const char* caller_mod_id) noexcept {
    return (caller_mod_id && caller_mod_id[0] != '\\0') ? std::string_view(caller_mod_id) : std::string_view("unknown");
}

inline std::string owner_or_unknown(const char* caller_mod_id) {
    return std::string(owner_or_unknown_sv(caller_mod_id));
}

} // namespace idl_bridge
"""


def _emit_set_field(tbl_var: str, field_spec: list, value_var: str, depth: int = 0) -> list[str]:
    kind = field_spec[0]
    key = field_spec[1]
    if not isinstance(key, str):
        raise ValueError(f"encoder field key must be a string: {field_spec!r}")
    key_lit = _cpp_string(key)

    if kind == "bool":
        expr = _field_expr(value_var, field_spec[2])
        return [f"idl_bridge::set_field_bool(lua, call, {tbl_var}, {key_lit}, static_cast<bool>({expr}));"]
    if kind == "integer":
        expr = _field_expr(value_var, field_spec[2])
        return [f"idl_bridge::set_field_int(lua, call, {tbl_var}, {key_lit}, static_cast<int64_t>({expr}));"]
    if kind == "number":
        expr = _field_expr(value_var, field_spec[2])
        return [f"idl_bridge::set_field_num(lua, call, {tbl_var}, {key_lit}, static_cast<double>({expr}));"]
    if kind in ("string", "c_string"):
        expr = _field_expr(value_var, field_spec[2])
        return [f"idl_bridge::set_field_str(lua, call, {tbl_var}, {key_lit}, {expr});"]
    if kind == "cstr":
        expr = _field_expr(value_var, field_spec[2])
        return [f"idl_bridge::set_field_str(lua, call, {tbl_var}, {key_lit}, ({expr}) ? std::string_view({expr}) : std::string_view{{}});"]
    if kind == "nonempty_string":
        expr = _field_expr(value_var, field_spec[2])
        return [f"if (!{expr}.empty()) idl_bridge::set_field_str(lua, call, {tbl_var}, {key_lit}, {expr});"]
    if kind == "opt_number":
        expr = _field_expr(value_var, field_spec[2])
        return [f"if ({expr}) idl_bridge::set_field_num(lua, call, {tbl_var}, {key_lit}, static_cast<double>(*{expr}));"]
    if kind == "opt_integer":
        expr = _field_expr(value_var, field_spec[2])
        return [f"if ({expr}) idl_bridge::set_field_int(lua, call, {tbl_var}, {key_lit}, static_cast<int64_t>(*{expr}));"]
    if kind == "opt_bool":
        expr = _field_expr(value_var, field_spec[2])
        return [f"if ({expr}) idl_bridge::set_field_bool(lua, call, {tbl_var}, {key_lit}, static_cast<bool>(*{expr}));"]
    if kind == "size":
        expr = _field_expr(value_var, field_spec[2])
        return [f"idl_bridge::set_field_int(lua, call, {tbl_var}, {key_lit}, static_cast<int64_t>({expr}.size()));"]
    if kind == "string_array":
        expr = _field_expr(value_var, field_spec[2])
        return [f"idl_bridge::set_field_table(lua, call, {tbl_var}, {key_lit}, idl_bridge::encode_string_array(lua, call, {expr}));"]
    if kind == "string_map":
        expr = _field_expr(value_var, field_spec[2])
        return [f"idl_bridge::set_field_table(lua, call, {tbl_var}, {key_lit}, idl_bridge::encode_string_map(lua, call, {expr}));"]
    if kind == "convert":
        conv_fn, member, scalar_kind = field_spec[2], field_spec[3], field_spec[4]
        if not CPP_NAME.fullmatch(conv_fn):
            raise ValueError(f"invalid converter function {conv_fn!r}")
        expr = f"{conv_fn}({_field_expr(value_var, member)})"
        if scalar_kind == "bool":
            return [f"idl_bridge::set_field_bool(lua, call, {tbl_var}, {key_lit}, static_cast<bool>({expr}));"]
        if scalar_kind == "integer":
            return [f"idl_bridge::set_field_int(lua, call, {tbl_var}, {key_lit}, static_cast<int64_t>({expr}));"]
        if scalar_kind == "number":
            return [f"idl_bridge::set_field_num(lua, call, {tbl_var}, {key_lit}, static_cast<double>({expr}));"]
        if scalar_kind in ("string", "cstr", "c_string"):
            return [f"idl_bridge::set_field_str(lua, call, {tbl_var}, {key_lit}, {expr});"]
        raise ValueError(f"unsupported convert scalar kind {scalar_kind!r}")
    if kind == "encoder":
        enc_fn, member = field_spec[2], field_spec[3]
        if not CPP_NAME.fullmatch(enc_fn):
            raise ValueError(f"invalid encoder function {enc_fn!r}")
        expr = _field_expr(value_var, member)
        return [f"idl_bridge::set_field_table(lua, call, {tbl_var}, {key_lit}, {enc_fn}(lua, call, {expr}));"]
    if kind == "opt_encoder":
        enc_fn, member = field_spec[2], field_spec[3]
        if not CPP_NAME.fullmatch(enc_fn):
            raise ValueError(f"invalid encoder function {enc_fn!r}")
        expr = _field_expr(value_var, member)
        return [f"if ({expr}) idl_bridge::set_field_table(lua, call, {tbl_var}, {key_lit}, {enc_fn}(lua, call, *{expr}));"]
    if kind == "encoder_array":
        enc_fn, member = field_spec[2], field_spec[3]
        if not CPP_NAME.fullmatch(enc_fn):
            raise ValueError(f"invalid encoder function {enc_fn!r}")
        expr = _field_expr(value_var, member)
        arr_var = f"arr_{depth}_{key}"
        idx_var = f"i_{depth}"
        return [
            "{",
            f"    const ArkLuaTableHandle {arr_var} = lua->lua_create_table(call, {expr}.size(), 0);",
            f"    for (size_t {idx_var} = 0; {idx_var} < {expr}.size(); ++{idx_var}) {{",
            f"        const ArkValue elem_v = idl_bridge::make_table({enc_fn}(lua, call, {expr}[{idx_var}]));",
            f"        (void)lua->lua_table_set_index(call, {arr_var}, static_cast<int64_t>({idx_var} + 1), &elem_v);",
            "    }",
            f"    idl_bridge::set_field_table(lua, call, {tbl_var}, {key_lit}, {arr_var});",
            "}",
        ]
    if kind == "inline_array":
        member, sub_fields = field_spec[2], field_spec[3]
        index_field = field_spec[4] if len(field_spec) > 4 else None
        expr = _field_expr(value_var, member)
        arr_var = f"arr_{depth}_{key}"
        idx_var = f"i_{depth}"
        elem_var = f"el_{depth}"
        sub_tbl = f"st_{depth}"
        inner = [f"const ArkLuaTableHandle {sub_tbl} = lua->lua_create_table(call, 0, {len(sub_fields)});"]
        for sf in sub_fields:
            inner.extend(_emit_set_field(sub_tbl, sf, elem_var, depth + 1))
        if index_field is not None:
            if not CPP_FIELD.fullmatch(index_field):
                raise ValueError(f"invalid index_field {index_field!r}")
            lua_idx = f"static_cast<int64_t>({elem_var}.{index_field}) + 1"
        else:
            lua_idx = f"static_cast<int64_t>({idx_var} + 1)"
        return [
            "{",
            f"    const ArkLuaTableHandle {arr_var} = lua->lua_create_table(call, {expr}.size(), 0);",
            f"    for (size_t {idx_var} = 0; {idx_var} < {expr}.size(); ++{idx_var}) {{",
            f"        const auto& {elem_var} = {expr}[{idx_var}];",
            *(f"        {ln}" for ln in inner),
            f"        const ArkValue elem_v = idl_bridge::make_table({sub_tbl});",
            f"        (void)lua->lua_table_set_index(call, {arr_var}, {lua_idx}, &elem_v);",
            "    }",
            f"    idl_bridge::set_field_table(lua, call, {tbl_var}, {key_lit}, {arr_var});",
            "}",
        ]
    raise ValueError(f"unsupported extension encoder field kind {kind!r}")


def emit_ext_record_lines(fields: list, value_var: str, tbl_var: str = "tbl") -> list[str]:
    lines = [
        f"const ArkLuaTableHandle {tbl_var} = lua->lua_create_table(call, 0, {len(fields)});",
        f"if ({tbl_var} != ARK_INVALID_LUA_TABLE_HANDLE) {{",
    ]
    seen: set[str] = set()
    for fspec in fields:
        if not isinstance(fspec, list) or len(fspec) < 3:
            raise ValueError(f"invalid record field spec {fspec!r}")
        key = fspec[1]
        if key in seen:
            raise ValueError(f"duplicate record field {key!r}")
        seen.add(key)
        lines.extend(f"    {ln}" for ln in _emit_set_field(tbl_var, fspec, value_var, 0))
    lines.append("}")
    return lines


def render_ext_encoder(enc: dict[str, Any]) -> list[str]:
    name = enc["name"]
    cpp_type = enc["cpp_type"]
    fields = enc["fields"]
    if not CPP_NAME.fullmatch(name) or not CPP_NAME.fullmatch(cpp_type) or not fields:
        raise ValueError(f"invalid extension encoder {enc!r}")
    body = emit_ext_record_lines(fields, "value", "tbl")
    return [
        f"[[maybe_unused]] inline ArkLuaTableHandle {name}(const ArkHostLuaBridgeAPI* lua, ArkLuaCallContext* call, const {cpp_type}& value) {{",
        *(f"    {ln}" for ln in body),
        "    return tbl;",
        "}",
        "",
    ]


def _emit_decode_field_lines(
    fspec: list,
    dst_var: str,
    tbl_var: str,
    *,
    ctx_expr: str | None = None,
    arg_vars: list[str] | None = None,
    fail_kind: str = "bool_error",
) -> list[str]:
    kind = fspec[0]
    if kind == "owner":
        member = fspec[1]
        return [f"{_field_expr(dst_var, member)} = idl_bridge::owner_or_unknown(caller_mod);"]
    if kind == "mod_id":
        member = fspec[1]
        return [f"{_field_expr(dst_var, member)} = std::string(idl_bridge::mod_id_sv(caller_mod));"]
    if kind == "const":
        member, val = fspec[1], fspec[2]
        return [f"{_field_expr(dst_var, member)} = {_cpp_literal(val)};"]
    if kind == "from_arg":
        arg_num, member = fspec[1], fspec[2]
        if not arg_vars or type(arg_num) is not int or not 1 <= arg_num <= len(arg_vars):
            raise ValueError(f"invalid from_arg reference {fspec!r}")
        return [f"{_field_expr(dst_var, member)} = {arg_vars[arg_num - 1]};"]
    if kind == "arg_i32":
        lua_idx, member = fspec[1], fspec[2]
        tmp = f"{dst_var}_a{lua_idx}"
        return [
            f"int64_t {tmp} = 0;",
            f"if (!idl_bridge::check_int_arg(lua, call, args, argc, {lua_idx - 1}, {tmp})) return false;",
            f"{_field_expr(dst_var, member)} = static_cast<int32_t>({tmp});",
        ]
    if kind == "arg_float":
        lua_idx, member = fspec[1], fspec[2]
        tmp = f"{dst_var}_a{lua_idx}"
        return [
            f"double {tmp} = 0.0;",
            f"if (!idl_bridge::check_num_arg(lua, call, args, argc, {lua_idx - 1}, {tmp})) return false;",
            f"{_field_expr(dst_var, member)} = static_cast<float>({tmp});",
        ]
    if kind == "arg_string":
        lua_idx, member = fspec[1], fspec[2]
        tmp = f"{dst_var}_a{lua_idx}"
        return [
            f"std::string_view {tmp};",
            f"if (!idl_bridge::check_string_arg(lua, call, args, argc, {lua_idx - 1}, {tmp})) return false;",
            f"{_field_expr(dst_var, member)} = std::string({tmp});",
        ]
    if kind == "arg_opt_nonempty_string":
        lua_idx, member, default = fspec[1], fspec[2], fspec[3]
        tmp = f"{dst_var}_a{lua_idx}"
        d_lit = _cpp_string(default)
        return [
            f"const std::string_view {tmp} = idl_bridge::opt_string_arg(args, argc, {lua_idx - 1}, {d_lit});",
            f"{_field_expr(dst_var, member)} = {tmp}.empty() ? std::string({d_lit}) : std::string({tmp});",
        ]

    key, member = fspec[1], fspec[2]
    dst = _field_expr(dst_var, member)
    if kind == "string":
        default = _cpp_string(fspec[3]) if len(fspec) > 3 else '""'
        return [f"{dst} = idl_bridge::field_string(lua, call, {tbl_var}, {_cpp_string(key)}, {default});"]
    if kind == "string_alias":
        if not isinstance(key, list) or len(key) < 2:
            raise ValueError(f"string_alias requires key list: {fspec!r}")
        lines = [f"{dst} = idl_bridge::field_string(lua, call, {tbl_var}, {_cpp_string(key[0])});"]
        for alt in key[1:]:
            lines.append(f"if ({dst}.empty()) {dst} = idl_bridge::field_string(lua, call, {tbl_var}, {_cpp_string(alt)});")
        return lines
    if kind == "nonempty_string":
        return [
            "{",
            f"    std::string tmp_s = idl_bridge::field_string(lua, call, {tbl_var}, {_cpp_string(key)});",
            f"    if (!tmp_s.empty()) {dst} = std::move(tmp_s);",
            "}",
        ]
    if kind == "convert_nonempty_string":
        conv_fn = fspec[3]
        if not CPP_NAME.fullmatch(conv_fn):
            raise ValueError(f"invalid converter {conv_fn!r}")
        extra_args = fspec[4:] if len(fspec) > 4 else []
        call_extra = []
        for ea in extra_args:
            if ea == "mod_id":
                call_extra.append("idl_bridge::mod_id_sv(caller_mod)")
            elif ea == "owner":
                call_extra.append("idl_bridge::owner_or_unknown_sv(caller_mod)")
            else:
                raise ValueError(f"unsupported extra arg {ea!r}")
        prefix = ", ".join(call_extra) + (", " if call_extra else "")
        return [
            "{",
            f"    const std::string tmp_s = idl_bridge::field_string(lua, call, {tbl_var}, {_cpp_string(key)});",
            f"    if (!tmp_s.empty()) {dst} = {conv_fn}({prefix}tmp_s);",
            "}",
        ]
    if kind == "bool":
        default = dst if (len(fspec) > 3 and fspec[3] == "cpp:keep") else (_cpp_literal(fspec[3]) if len(fspec) > 3 else "false")
        return [f"{dst} = idl_bridge::field_bool(lua, call, {tbl_var}, {_cpp_string(key)}, {default});"]
    if kind in ("i32", "int"):
        default = dst if (len(fspec) > 3 and fspec[3] == "cpp:keep") else (_cpp_literal(fspec[3]) if len(fspec) > 3 else "0")
        return [f"{dst} = idl_bridge::field_int(lua, call, {tbl_var}, {_cpp_string(key)}, {default});"]
    if kind == "u64":
        default = dst if (len(fspec) > 3 and fspec[3] == "cpp:keep") else (_cpp_literal(fspec[3]) if len(fspec) > 3 else "0")
        return [f"{dst} = idl_bridge::field_u64(lua, call, {tbl_var}, {_cpp_string(key)}, {default});"]
    if kind == "float":
        default = dst if (len(fspec) > 3 and fspec[3] == "cpp:keep") else (_cpp_float_literal(fspec[3]) if len(fspec) > 3 else "0.0f")
        return [f"{dst} = idl_bridge::field_float(lua, call, {tbl_var}, {_cpp_string(key)}, {default});"]
    if kind == "raw_float":
        default = dst if (len(fspec) > 3 and fspec[3] == "cpp:keep") else (_cpp_float_literal(fspec[3]) if len(fspec) > 3 else "0.0f")
        return [f"{dst} = idl_bridge::field_raw_float(lua, call, {tbl_var}, {_cpp_string(key)}, {default});"]
    if kind == "double":
        default = dst if (len(fspec) > 3 and fspec[3] == "cpp:keep") else (_cpp_literal(fspec[3]) if len(fspec) > 3 else "0.0")
        return [f"{dst} = idl_bridge::field_double(lua, call, {tbl_var}, {_cpp_string(key)}, {default});"]
    if kind == "byte":
        default = dst if (len(fspec) > 3 and fspec[3] == "cpp:keep") else (_cpp_literal(fspec[3]) if len(fspec) > 3 else "255")
        return [f"{dst} = idl_bridge::field_byte(lua, call, {tbl_var}, {_cpp_string(key)}, {default});"]
    if kind == "string_array":
        skip_empty = "true" if (len(fspec) > 3 and fspec[3]) else "false"
        return [f"{dst} = idl_bridge::field_string_array(lua, call, {tbl_var}, {_cpp_string(key)}, {skip_empty});"]
    if kind == "string_map":
        coerce = "true" if (len(fspec) > 3 and fspec[3]) else "false"
        return [f"{dst} = idl_bridge::field_string_map(lua, call, {tbl_var}, {_cpp_string(key)}, {coerce});"]
    if kind == "enum_map":
        mapping, default_lit = fspec[3], fspec[4]
        if not isinstance(mapping, dict) or not mapping:
            raise ValueError(f"enum_map requires non-empty mapping: {fspec!r}")
        lines = [
            "{",
            f"    const std::string raw_e = idl_bridge::field_string(lua, call, {tbl_var}, {_cpp_string(key)});",
        ]
        first = True
        for k_str, cpp_enum in mapping.items():
            kw = "if" if first else "else if"
            first = False
            lines.append(f"    {kw} (raw_e == {_cpp_string(k_str)}) {dst} = {_cpp_literal(cpp_enum)};")
        lines.append(f"    else {dst} = {_cpp_literal(default_lit)};")
        lines.append("}")
        return lines
    if kind == "enum_parse":
        parse_fn, err_msg = fspec[3], fspec[4]
        if not CPP_NAME.fullmatch(parse_fn) or not isinstance(err_msg, str):
            raise ValueError(f"invalid enum_parse {fspec!r}")
        if fail_kind != "bool_error":
            raise ValueError("enum_parse is only supported in bool_error wrappers")
        return [
            "{",
            f"    const std::string raw_e = idl_bridge::field_string(lua, call, {tbl_var}, {_cpp_string(key)});",
            "    if (!raw_e.empty()) {",
            f"        if (const auto parsed = {parse_fn}(raw_e)) {{",
            f"            {dst} = *parsed;",
            "        } else {",
            f"            idl_bridge::push_mutation_status(lua, call, false, {_cpp_string(err_msg)});",
            "            return true;",
            "        }",
            "    }",
            "}",
        ]
    if kind == "callback_ref":
        if not ctx_expr:
            raise ValueError("callback_ref requires bridge.ctx_expr")
        return [
            "if (lua->lua_retain_callback) {",
            "    ArkValue cbv{};",
            f"    if (lua->lua_table_get_field(call, {tbl_var}, {_cpp_string(key)}, &cbv) && cbv.type == ARK_VAL_CALLBACK) {{",
            f"        {dst} = lua->lua_retain_callback({ctx_expr}, call, cbv.callback_ref);",
            "    }",
            "}",
        ]
    raise ValueError(f"unsupported extension table_struct field kind {kind!r}")


def render_ext_decoder(dec: dict[str, Any]) -> list[str]:
    name = dec["name"]
    cpp_type = dec["cpp_type"]
    fields = dec["fields"]
    if not CPP_NAME.fullmatch(name) or not CPP_NAME.fullmatch(cpp_type) or not fields:
        raise ValueError(f"invalid extension decoder {dec!r}")
    body = [f"{cpp_type} out{{}};"]
    for fspec in fields:
        body.extend(_emit_decode_field_lines(fspec, "out", "tbl"))
    body.append("return out;")
    return [
        f"[[maybe_unused]] inline {cpp_type} {name}(const ArkHostLuaBridgeAPI* lua, ArkLuaCallContext* call, ArkLuaTableHandle tbl) {{",
        *(f"    {ln}" for ln in body),
        "}",
        "",
    ]


def _emit_ext_arg_read(
    arg: list,
    var: str,
    arg_vars: list[str],
    ctx_expr: str | None,
    result_kind: str,
) -> tuple[list[str], str]:
    """Emit statements preparing `var` and return `(lines, call_expr)`."""
    kind, *params = arg
    if kind == "move":
        inner = params[0]
        lines, expr = _emit_ext_arg_read(inner, var, arg_vars, ctx_expr, result_kind)
        return lines, f"std::move({expr})"
    if kind == "mod_id":
        return [f"const std::string_view {var} = idl_bridge::mod_id_sv(caller_mod);"], var
    if kind == "mod_id_str":
        return [f"const std::string {var}(caller_mod ? caller_mod : \"\");"], var
    if kind == "owner":
        return [f"const std::string_view {var} = idl_bridge::owner_or_unknown_sv(caller_mod);"], var
    if kind == "owner_str":
        return [f"const std::string {var} = idl_bridge::owner_or_unknown(caller_mod);"], var
    if kind == "constant":
        return [], _cpp_literal(params[0])
    if kind == "ext":
        return [], "ext"
    if kind == "build_struct":
        cpp_type, fields = params[0], params[1]
        if not CPP_NAME.fullmatch(cpp_type) or not isinstance(fields, list):
            raise ValueError(f"invalid build_struct {arg!r}")
        lines = [f"{cpp_type} {var}{{}};"]
        for fspec in fields:
            lines.extend(
                _emit_decode_field_lines(
                    fspec, var, "ARK_INVALID_LUA_TABLE_HANDLE", ctx_expr=ctx_expr, arg_vars=arg_vars, fail_kind=result_kind
                )
            )
        return lines, var
    if kind == "ext_call":
        method = params[0]
        if not CPP_NAME.fullmatch(method):
            raise ValueError(f"invalid ext_call method {method!r}")
        return [], f"ext->{method}()"
    if kind == "call_fn":
        fn_name, *sub_args = params
        if not CPP_NAME.fullmatch(fn_name):
            raise ValueError(f"invalid call_fn {fn_name!r}")
        lines: list[str] = []
        sub_exprs: list[str] = []
        for idx_s, sa in enumerate(sub_args):
            sub_var = f"{var}_p{idx_s}"
            s_lines, s_expr = _emit_ext_arg_read(sa, sub_var, arg_vars, ctx_expr, result_kind)
            lines.extend(s_lines)
            sub_exprs.append(s_expr)
        lines.append(f"const auto {var} = {fn_name}({', '.join(sub_exprs)});")
        return lines, var
    if kind == "table_struct":
        lua_idx, cpp_type, fields = params[0], params[1], params[2]
        if type(lua_idx) is not int or lua_idx < 1 or not CPP_NAME.fullmatch(cpp_type) or not isinstance(fields, list):
            raise ValueError(f"invalid table_struct {arg!r}")
        tbl_var = f"{var}_tbl"
        lines = [
            f"ArkLuaTableHandle {tbl_var} = ARK_INVALID_LUA_TABLE_HANDLE;",
            f"if (!idl_bridge::check_table_arg(lua, call, args, argc, {lua_idx - 1}, {tbl_var})) return false;",
            f"{cpp_type} {var}{{}};",
        ]
        for fspec in fields:
            lines.extend(
                _emit_decode_field_lines(
                    fspec, var, tbl_var, ctx_expr=ctx_expr, arg_vars=arg_vars, fail_kind=result_kind
                )
            )
        return lines, var
    if kind == "opt_table_struct":
        lua_idx, cpp_type, fields = params[0], params[1], params[2]
        if type(lua_idx) is not int or lua_idx < 1 or not CPP_NAME.fullmatch(cpp_type) or not isinstance(fields, list):
            raise ValueError(f"invalid opt_table_struct {arg!r}")
        tbl_var = f"{var}_tbl"
        inner_lines: list[str] = []
        for fspec in fields:
            inner_lines.extend(
                _emit_decode_field_lines(
                    fspec, var, tbl_var, ctx_expr=ctx_expr, arg_vars=arg_vars, fail_kind=result_kind
                )
            )
        lines = [
            f"{cpp_type} {var}{{}};",
            f"if (args && argc > {lua_idx - 1} && args[{lua_idx - 1}].type == ARK_VAL_TABLE) {{",
            f"    const ArkLuaTableHandle {tbl_var} = args[{lua_idx - 1}].table_handle;",
            *(f"    {ln}" for ln in inner_lines),
            "}",
        ]
        return lines, var
    if kind == "decoder":
        lua_idx, dec_fn = params[0], params[1]
        if type(lua_idx) is not int or lua_idx < 1 or not CPP_NAME.fullmatch(dec_fn):
            raise ValueError(f"invalid decoder arg {arg!r}")
        tbl_var = f"{var}_tbl"
        return [
            f"ArkLuaTableHandle {tbl_var} = ARK_INVALID_LUA_TABLE_HANDLE;",
            f"if (!idl_bridge::check_table_arg(lua, call, args, argc, {lua_idx - 1}, {tbl_var})) return false;",
            f"auto {var} = {dec_fn}(lua, call, {tbl_var});",
        ], var
    if kind == "table_field":
        lua_idx, key, ftype = params[0], params[1], params[2]
        default = params[3] if len(params) > 3 else None
        if type(lua_idx) is not int or lua_idx < 1 or not isinstance(key, str):
            raise ValueError(f"invalid table_field {arg!r}")
        tbl_var = f"req_tbl_{lua_idx}"
        if ftype == "string":
            d = _cpp_string(default) if default is not None else '""'
            return [f"const std::string {var} = idl_bridge::field_string(lua, call, {tbl_var}, {_cpp_string(key)}, {d});"], var
        if ftype == "float":
            d = _cpp_float_literal(default) if default is not None else "0.0f"
            return [f"const float {var} = idl_bridge::field_float(lua, call, {tbl_var}, {_cpp_string(key)}, {d});"], var
        if ftype == "bool":
            d = _cpp_literal(default) if default is not None else "false"
            return [f"const bool {var} = idl_bridge::field_bool(lua, call, {tbl_var}, {_cpp_string(key)}, {d});"], var
        if ftype == "i32":
            d = _cpp_literal(default) if default is not None else "0"
            return [f"const int32_t {var} = idl_bridge::field_int(lua, call, {tbl_var}, {_cpp_string(key)}, {d});"], var
        if ftype == "u64":
            d = _cpp_literal(default) if default is not None else "0"
            return [f"const uint64_t {var} = idl_bridge::field_u64(lua, call, {tbl_var}, {_cpp_string(key)}, {d});"], var
        raise ValueError(f"unsupported table_field type {ftype!r}")
    if kind == "opt_table_field":
        lua_idx, key, ftype, default = params[0], params[1], params[2], params[3]
        if type(lua_idx) is not int or lua_idx < 1 or not isinstance(key, str):
            raise ValueError(f"invalid opt_table_field {arg!r}")
        cidx = lua_idx - 1
        if ftype == "u64":
            d = _cpp_literal(default)
            return [
                f"uint64_t {var} = {d};",
                f"if (args && argc > {cidx} && args[{cidx}].type == ARK_VAL_TABLE) {{",
                "    ArkValue tfv{};",
                f"    if (lua->lua_table_get_field(call, args[{cidx}].table_handle, {_cpp_string(key)}, &tfv) && tfv.type == ARK_VAL_INT) {{",
                f"        {var} = static_cast<uint64_t>(tfv.int_val);",
                "    }",
                "}",
            ], var
        if ftype == "bool":
            d = _cpp_literal(default)
            return [
                f"bool {var} = {d};",
                f"if (args && argc > {cidx} && args[{cidx}].type == ARK_VAL_TABLE) {{",
                f"    {var} = idl_bridge::field_bool(lua, call, args[{cidx}].table_handle, {_cpp_string(key)}, {d});",
                "}",
            ], var
        raise ValueError(f"unsupported opt_table_field type {ftype!r}")
    if kind == "retained_callback":
        lua_idx = params[0]
        if type(lua_idx) is not int or lua_idx < 1 or not ctx_expr:
            raise ValueError(f"invalid retained_callback {arg!r}")
        raw_var = f"{var}_raw"
        return [
            f"ArkLuaCallbackRef {raw_var} = ARK_INVALID_LUA_CALLBACK_REF;",
            f"if (!idl_bridge::check_fn_arg(lua, call, args, argc, {lua_idx - 1}, {raw_var})) return false;",
            f"const ArkLuaCallbackRef {var} = lua->lua_retain_callback({ctx_expr}, call, {raw_var});",
            f"if ({var} == ARK_INVALID_LUA_CALLBACK_REF) {{ idl_bridge::push_int(lua, call, 0); return true; }}",
        ], var
    if kind == "opt_float_ref":
        lua_idx, ref_arg_num = params[0], params[1]
        if type(lua_idx) is not int or lua_idx < 1 or type(ref_arg_num) is not int or not 1 <= ref_arg_num <= len(arg_vars):
            raise ValueError(f"invalid opt_float_ref {arg!r}")
        ref_var = arg_vars[ref_arg_num - 1]
        return [f"const float {var} = static_cast<float>(idl_bridge::opt_num_arg(args, argc, {lua_idx - 1}, {ref_var}));"], var

    lua_idx, *defaults = params
    if type(lua_idx) is not int or lua_idx < 1:
        raise ValueError(f"invalid extension Lua argument {arg!r}")
    cidx = lua_idx - 1

    if kind == "bool":
        default = _cpp_literal(defaults[0]) if defaults else "false"
        return [f"const bool {var} = idl_bridge::arg_to_bool(args, argc, {cidx}, {default});"], var
    if kind == "string_view":
        if defaults:
            raise ValueError("use opt_string_view for default string_view")
        return [
            f"std::string_view {var};",
            f"if (!idl_bridge::check_string_arg(lua, call, args, argc, {cidx}, {var})) return false;",
        ], var
    if kind == "string":
        if defaults:
            default = _cpp_string(defaults[0])
            return [f"const std::string {var}(idl_bridge::opt_string_arg(args, argc, {cidx}, {default}));"], var
        sv = f"{var}_sv"
        return [
            f"std::string_view {sv};",
            f"if (!idl_bridge::check_string_arg(lua, call, args, argc, {cidx}, {sv})) return false;",
            f"std::string {var}({sv});",
        ], var
    if kind == "opt_string_view":
        default = _cpp_string(defaults[0]) if defaults else '""'
        return [f"const std::string_view {var} = idl_bridge::opt_string_arg(args, argc, {cidx}, {default});"], var
    if kind == "opt_nonempty_string_view":
        default = _cpp_string(defaults[0])
        return [
            f"std::string_view {var} = idl_bridge::opt_string_arg(args, argc, {cidx}, {default});",
            f"if ({var}.empty()) {var} = {default};",
        ], var
    if kind == "nil_or_string_view":
        return [
            f"std::string_view {var};",
            f"if (!idl_bridge::nil_or_string_arg(lua, call, args, argc, {cidx}, {var})) return false;",
        ], var
    if kind == "opt_i32_checked":
        default = _cpp_literal(defaults[0])
        raw_var = f"{var}_raw"
        return [
            f"int64_t {raw_var} = {default};",
            f"if (!idl_bridge::opt_int_checked_arg(lua, call, args, argc, {cidx}, {default}, {raw_var})) return false;",
            f"const int32_t {var} = static_cast<int32_t>({raw_var});",
        ], var
    if kind == "ranged_i32":
        lo, hi = defaults[0], defaults[1]
        err_msg = defaults[2] if len(defaults) > 2 else None
        raw_var = f"{var}_raw"
        lines = [
            f"int64_t {raw_var} = 0;",
            f"if (!idl_bridge::check_int_arg(lua, call, args, argc, {cidx}, {raw_var})) return false;",
        ]
        if err_msg is not None:
            lines.append(
                f"if ({raw_var} < {_cpp_literal(lo)} || {raw_var} > {_cpp_literal(hi)}) {{ "
                f"idl_bridge::push_mutation_status(lua, call, false, {_cpp_string(err_msg)}); return true; }}"
            )
        else:
            lines.append(
                f"if ({raw_var} < {_cpp_literal(lo)} || {raw_var} > {_cpp_literal(hi)}) {{ "
                "idl_bridge::push_bool(lua, call, false); return true; }"
            )
        lines.append(f"const int32_t {var} = static_cast<int32_t>({raw_var});")
        return lines, var
    if kind == "opt_ranged_i32":
        default, lo, hi = defaults[0], defaults[1], defaults[2]
        raw_var = f"{var}_raw"
        return [
            f"const int64_t {raw_var} = idl_bridge::opt_int_arg(args, argc, {cidx}, {_cpp_literal(default)});",
            f"if ({raw_var} < {_cpp_literal(lo)} || {raw_var} > {_cpp_literal(hi)}) {{ idl_bridge::push_bool(lua, call, false); return true; }}",
            f"const int32_t {var} = static_cast<int32_t>({raw_var});",
        ], var
    if kind == "pos_u64":
        raw_var = f"{var}_raw"
        return [
            f"int64_t {raw_var} = 0;",
            f"if (!idl_bridge::check_int_arg(lua, call, args, argc, {cidx}, {raw_var})) return false;",
            f"if ({raw_var} <= 0) {{ idl_bridge::push_bool(lua, call, false); return true; }}",
            f"const uint64_t {var} = static_cast<uint64_t>({raw_var});",
        ], var
    if kind in INTEGER_ARGS:
        cpp_t = INTEGER_ARGS[kind]
        if defaults:
            return [f"const {cpp_t} {var} = static_cast<{cpp_t}>(idl_bridge::opt_int_arg(args, argc, {cidx}, {_cpp_literal(defaults[0])}));"], var
        raw_var = f"{var}_raw"
        return [
            f"int64_t {raw_var} = 0;",
            f"if (!idl_bridge::check_int_arg(lua, call, args, argc, {cidx}, {raw_var})) return false;",
            f"const {cpp_t} {var} = static_cast<{cpp_t}>({raw_var});",
        ], var
    if kind in NUMBER_ARGS:
        cpp_t = NUMBER_ARGS[kind]
        if defaults:
            return [f"const {cpp_t} {var} = static_cast<{cpp_t}>(idl_bridge::opt_num_arg(args, argc, {cidx}, {_cpp_literal(defaults[0])}));"], var
        raw_var = f"{var}_raw"
        return [
            f"double {raw_var} = 0.0;",
            f"if (!idl_bridge::check_num_arg(lua, call, args, argc, {cidx}, {raw_var})) return false;",
            f"const {cpp_t} {var} = static_cast<{cpp_t}>({raw_var});",
        ], var
    raise ValueError(f"unsupported extension Lua argument kind {kind!r}")


def _emit_ext_missing(kind: str, binding: dict[str, Any], bridge: dict[str, Any]) -> list[str]:
    if kind == "void":
        return ["return true;"]
    if kind == "bool" or kind == "success":
        return ["idl_bridge::push_bool(lua, call, false);", "return true;"]
    if kind == "bool_error":
        msg = binding.get("missing") or bridge.get("missing_error") or "service unavailable"
        return [f"idl_bridge::push_mutation_status(lua, call, false, {_cpp_string(msg)});", "return true;"]
    if kind == "bool_error_opt":
        msg = binding.get("missing")
        if msg:
            return [f"idl_bridge::push_mutation_status(lua, call, false, {_cpp_string(msg)});", "return true;"]
        return ["idl_bridge::push_bool(lua, call, false);", "return true;"]
    if kind == "integer":
        return [f"idl_bridge::push_int(lua, call, {_cpp_literal(binding.get('missing', 0))});", "return true;"]
    if kind == "number":
        return [f"idl_bridge::push_num(lua, call, {_cpp_literal(binding.get('missing', 0.0))});", "return true;"]
    if kind.startswith("optional_") or kind == "nonempty_string":
        return ["idl_bridge::push_nil(lua, call);", "return true;"]
    if kind == "array":
        return ["idl_bridge::push_table(lua, call, lua->lua_create_table(call, 0, 0));", "return true;"]
    if kind in ("record", "encoder") and binding.get("missing") == "default":
        cpp_t = binding.get("default_type")
        if not cpp_t or not CPP_NAME.fullmatch(cpp_t):
            raise ValueError("default missing record/encoder requires default_type")
        if kind == "encoder":
            enc = binding["encoder"]
            return [f"const {cpp_t} value{{}};", f"idl_bridge::push_table(lua, call, {enc}(lua, call, value));", "return true;"]
        return [f"const {cpp_t} value{{}};", *emit_ext_record_lines(binding["fields"], "value", "tbl"), "idl_bridge::push_table(lua, call, tbl);", "return true;"]
    return ["idl_bridge::push_nil(lua, call);", "return true;"]


def _emit_ext_result(kind: str, binding: dict[str, Any], call_expr: str, retained_var: str | None, ctx_expr: str | None) -> list[str]:
    if kind == "void":
        return [f"{call_expr};", "return true;"]
    if kind == "success":
        return [f"{call_expr};", "idl_bridge::push_bool(lua, call, true);", "return true;"]
    if kind == "bool":
        return [f"idl_bridge::push_bool(lua, call, static_cast<bool>({call_expr}));", "return true;"]
    if kind == "integer":
        lines = [f"const auto value = {call_expr};"]
        if retained_var and ctx_expr:
            lines.append(
                f"if (value == 0 && lua->lua_release_callback) lua->lua_release_callback({ctx_expr}, {retained_var});"
            )
        lines.append("idl_bridge::push_int(lua, call, static_cast<int64_t>(value));")
        lines.append("return true;")
        return lines
    if kind == "number":
        return [f"idl_bridge::push_num(lua, call, static_cast<double>({call_expr}));", "return true;"]
    if kind == "string":
        return [f"const auto value = {call_expr};", "idl_bridge::push_str(lua, call, value);", "return true;"]
    if kind == "nonempty_string":
        return [
            f"const auto value = {call_expr};",
            "if (!value.empty()) idl_bridge::push_str(lua, call, value);",
            "else idl_bridge::push_nil(lua, call);",
            "return true;",
        ]
    if kind == "bool_error":
        return [
            "std::string error;",
            f"const bool ok = {call_expr};",
            "idl_bridge::push_mutation_status(lua, call, ok, error);",
            "return true;",
        ]
    if kind == "bool_error_opt":
        return [
            "std::string error;",
            f"const bool ok = {call_expr};",
            "idl_bridge::push_bool(lua, call, ok);",
            "if (!ok && !error.empty()) idl_bridge::push_str(lua, call, error);",
            "return true;",
        ]
    if kind == "tuple":
        fields = binding["fields"]
        lines = [f"const auto value = {call_expr};"]
        for f in fields:
            lines.append(f"idl_bridge::push_num(lua, call, static_cast<double>({_field_expr('value', f)}));")
        lines.append("return true;")
        return lines
    if kind == "string_array":
        return [
            f"const auto value = {call_expr};",
            "idl_bridge::push_table(lua, call, idl_bridge::encode_string_array(lua, call, value));",
            "return true;",
        ]

    if out_param := binding.get("out_param"):
        if not CPP_NAME.fullmatch(out_param):
            raise ValueError(f"invalid out_param {out_param!r}")
        lines = [f"{out_param} value{{}};", f"(void){call_expr};"]
    else:
        lines = [f"const auto value = {call_expr};"]

    val_ref = "value"
    if kind.startswith("optional_"):
        lines.append("if (!value) { idl_bridge::push_nil(lua, call); return true; }")
        val_ref = "(*value)"
        kind = kind.removeprefix("optional_")

    if kind == "string":
        return [*lines, f"idl_bridge::push_str(lua, call, {val_ref});", "return true;"]
    if kind == "encoder":
        enc = binding["encoder"]
        if not CPP_NAME.fullmatch(enc):
            raise ValueError(f"invalid encoder {enc!r}")
        extra = ""
        if binding.get("encoder_pass_ext"):
            extra = ", ext"
        return [*lines, f"idl_bridge::push_table(lua, call, {enc}(lua, call, {val_ref}{extra}));", "return true;"]
    if kind == "record":
        return [*lines, *emit_ext_record_lines(binding["fields"], val_ref, "tbl"), "idl_bridge::push_table(lua, call, tbl);", "return true;"]
    if kind == "array":
        enc = binding.get("encoder")
        fields = binding.get("fields")
        extra = ", ext" if binding.get("encoder_pass_ext") else ""
        if enc:
            if not CPP_NAME.fullmatch(enc):
                raise ValueError(f"invalid encoder {enc!r}")
            elem_lines = [f"const ArkValue elem_v = idl_bridge::make_table({enc}(lua, call, value[i]{extra}));"]
        elif fields:
            elem_lines = [
                *emit_ext_record_lines(fields, "value[i]", "etbl"),
                "const ArkValue elem_v = idl_bridge::make_table(etbl);",
            ]
        elif binding.get("element") == "string":
            elem_lines = ["const ArkValue elem_v = idl_bridge::make_str(value[i]);"]
        else:
            raise ValueError("extension array result requires encoder, fields, or element: string")
        return [
            *lines,
            "const ArkLuaTableHandle arr = lua->lua_create_table(call, value.size(), 0);",
            "for (size_t i = 0; i < value.size(); ++i) {",
            *(f"    {ln}" for ln in elem_lines),
            "    (void)lua->lua_table_set_index(call, arr, static_cast<int64_t>(i + 1), &elem_v);",
            "}",
            "idl_bridge::push_table(lua, call, arr);",
            "return true;",
        ]
    raise ValueError(f"unsupported extension Lua result kind {kind!r}")


def render_ext_wrapper(callback: str, binding: dict[str, Any], bridge: dict[str, Any]) -> list[str]:
    allowed = {
        "method", "function", "constant_result", "args", "result", "fields", "encoder",
        "encoder_pass_ext", "element", "missing", "default_type", "before_service",
        "read_order", "needs_ctx", "out_param", "require_nonempty_caller",
    }
    if set(binding) - allowed:
        raise ValueError(f"unknown extension bind properties {sorted(set(binding) - allowed)}")
    if not CPP_NAME.fullmatch(callback):
        raise ValueError(f"invalid callback name {callback!r}")

    state_type = bridge.get("state_type")
    ext_expr = bridge.get("ext_expr", "active_extension()")
    lua_expr = bridge.get("lua_expr", bridge.get("host_expr", "ext->lua_bridge()"))
    ctx_expr = bridge.get("ctx_expr")
    allow_null_ext = bool(bridge.get("allow_null_ext", False))
    for expr in (ext_expr, lua_expr, ctx_expr):
        if expr and not CPP_EXPR_REF.fullmatch(expr):
            raise ValueError(f"invalid bridge expression {expr!r}")

    kind = binding["result"]
    lines = [
        f"static bool {callback}(ArkLuaCallContext* call, const char* caller_mod,",
        "                       const ArkValue* args, size_t argc, void* ud) {",
        "    (void)call; (void)caller_mod; (void)args; (void)argc; (void)ud;",
    ]

    if state_type:
        if not CPP_NAME.fullmatch(state_type):
            raise ValueError(f"invalid state_type {state_type!r}")
        lines.append(f"    auto* st = static_cast<{state_type}*>(ud);")
        lines.append("    if (!st || !st->lua) return false;")
        lines.append("    const ArkHostLuaBridgeAPI* lua = st->lua;")
        lines.append("    auto* ext = st->ext;")
        lines.append("    (void)lua; (void)ext;")
        effective_ctx = "st->ctx"
    else:
        ext_type = "auto" if bridge.get("ext_returns_lease", False) else "auto*"
        lines.append(f"    {ext_type} ext = {ext_expr};")
        if kind == "void" and not binding.get("needs_ctx"):
            lines.append("    if (!ext) return true;")
            lines.append(f"    const ArkHostLuaBridgeAPI* lua = {lua_expr};")
            lines.append("    (void)lua;")
        else:
            guard_parts = ["!ext", f"!{lua_expr}"]
            if binding.get("needs_ctx"):
                if not ctx_expr:
                    raise ValueError("needs_ctx requires bridge.ctx_expr")
                guard_parts.append(f"!{ctx_expr}")
            lines.append(f"    if ({' || '.join(guard_parts)}) return false;")
            lines.append(f"    const ArkHostLuaBridgeAPI* lua = {lua_expr};")
        effective_ctx = ctx_expr

    if "constant_result" in binding:
        val = binding["constant_result"]
        if kind == "bool":
            lines.append(f"    idl_bridge::push_bool(lua, call, {_cpp_literal(val)});")
        elif kind == "integer":
            lines.append(f"    idl_bridge::push_int(lua, call, {_cpp_literal(val)});")
        else:
            raise ValueError(f"unsupported constant_result kind {kind!r}")
        lines.extend(["    return true;", "}", ""])
        return lines

    method = binding.get("method")
    function = binding.get("function")
    if bool(method) == bool(function):
        raise ValueError("choose exactly one of method or function")
    target = method or function
    if not isinstance(target, str) or not CPP_NAME.fullmatch(target):
        raise ValueError(f"invalid target {target!r}")

    args = binding.get("args", [])
    arg_vars = [f"arg{i}" for i in range(1, len(args) + 1)]
    read_order = binding.get("read_order", list(range(1, len(args) + 1)))
    if any(type(i) is not int for i in read_order) or sorted(read_order) != list(range(1, len(args) + 1)):
        raise ValueError("read_order must list every argument index 1..N once")

    # Pre-check any required table indices referenced by table_field args
    checked_tables: set[int] = set()
    pre_table_lines: list[str] = []
    for a in args:
        if a[0] == "table_field" and a[1] not in checked_tables:
            checked_tables.add(a[1])
            pre_table_lines.extend([
                f"ArkLuaTableHandle req_tbl_{a[1]} = ARK_INVALID_LUA_TABLE_HANDLE;",
                f"if (!idl_bridge::check_table_arg(lua, call, args, argc, {a[1] - 1}, req_tbl_{a[1]})) return false;",
            ])

    arg_stmt_blocks: list[list[str]] = []
    call_exprs: list[str] = [""] * len(args)
    retained_var: str | None = None
    for idx in read_order:
        a = args[idx - 1]
        v = arg_vars[idx - 1]
        if a[0] == "retained_callback":
            retained_var = v
        stmts, cexpr = _emit_ext_arg_read(a, v, arg_vars, effective_ctx, kind)
        arg_stmt_blocks.append(stmts)
        call_exprs[idx - 1] = cexpr

    before = binding.get("before_service", len(args) if (allow_null_ext and not function) else 0)
    if type(before) is not int or not 0 <= before <= len(args):
        raise ValueError("before_service must be within 0..len(args)")

    lines.extend(f"    {ln}" for ln in pre_table_lines)
    for block in arg_stmt_blocks[:before]:
        lines.extend(f"    {ln}" for ln in block)

    if allow_null_ext and method:
        lines.append("    if (!ext) {")
        lines.extend(f"        {ln}" for ln in _emit_ext_missing(kind, binding, bridge))
        lines.append("    }")

    for block in arg_stmt_blocks[before:]:
        lines.extend(f"    {ln}" for ln in block)

    if binding.get("require_nonempty_caller"):
        lines.append("    if (idl_bridge::mod_id_sv(caller_mod).empty()) { idl_bridge::push_bool(lua, call, false); return true; }")

    if binding.get("out_param"):
        call_exprs.append("&value")
    if kind in ("bool_error", "bool_error_opt"):
        call_exprs.append("&error")

    receiver = "ext->" if method else ""
    call_expr = f"{receiver}{target}({', '.join(call_exprs)})"

    lines.extend(f"    {ln}" for ln in _emit_ext_result(kind, binding, call_expr, retained_var, effective_ctx))
    lines.extend(["}", ""])
    return lines


def render_ext_registration(
    binding: dict[str, Any],
    ns: dict[str, Any],
    functions: list[dict[str, Any]],
    default_stability: str,
) -> list[str]:
    ident = binding["id"]
    bridge = binding.get("bridge", {})
    user_data = bridge.get("user_data", "nullptr")
    if user_data != "nullptr" and not CPP_EXPR_REF.fullmatch(user_data):
        raise ValueError(f"invalid bridge user_data {user_data!r}")

    array_name = f"k_{ident}_functions"
    ns_stab = EXT_STABILITIES[binding.get("stability", "stable")]
    lines = [
        f"static bool idl_register_{ident}(const ArkModContext* ctx, const ArkHostLuaBridgeAPI* lua) {{",
        "    if (!ctx || !lua || !lua->register_lua_namespace) return false;",
        f"    static constexpr ArkNativeLuaFunctionSpec {array_name}[] = {{",
    ]
    for fn in functions:
        stab = EXT_STABILITIES[fn.get("stability", binding.get("stability", default_stability))]
        fields = [
            _cpp_string(fn["name"]),
            fn["c_fn"],
            user_data,
            fn.get("capability", "ARK_CAP_NONE"),
            EXT_TIERS[fn.get("tier", "standard")],
            EXT_THREADS[fn.get("thread", "main_gl")],
            stab,
            _cpp_string(fn.get("signature")),
            _cpp_string(str(fn.get("since", "0.1"))),
            _cpp_string(fn.get("doc")),
            str(fn.get("auto_gate", False)).lower(),
            "{0, 0, 0, 0, 0, 0, 0}",
        ]
        lines.append("        {" + ", ".join(fields) + "},")
    since = _cpp_string(str(binding.get("since", ns.get("since", "0.1"))))
    doc = _cpp_string(binding.get("doc", ns.get("doc")))
    lines.extend([
        "    };",
        "    const ArkNativeLuaNamespaceSpec ns{",
        f"        {_cpp_string(ns['path'])},",
        f"        {array_name},",
        f"        std::size({array_name}),",
        f"        {since},",
        f"        {doc},",
        f"        {ns_stab},",
        "        {0, 0, 0, 0},",
        "    };",
        "    return lua->register_lua_namespace(ctx, &ns);",
        "}",
        "",
        f"[[maybe_unused]] static void idl_unregister_{ident}(const ArkModContext* ctx, const ArkHostLuaBridgeAPI* lua) {{",
        "    if (!ctx || !lua || !lua->unregister_lua_namespace) return;",
        f"    (void)lua->unregister_lua_namespace(ctx, {_cpp_string(ns['path'])});",
        "}",
        "",
    ])
    return lines


def render_extension_header(
    marker: str,
    source: str,
    encoders: list[dict[str, Any]],
    decoders: list[dict[str, Any]],
    wrappers: dict[str, tuple[dict[str, Any], dict[str, Any]]],
    custom_callbacks: list[str],
    registrations: list[list[str]],
) -> tuple[str, list[str]]:
    errors: list[str] = []
    lines = [
        marker,
        f"// Source: {source}",
        "",
        IDL_BRIDGE_HELPERS,
    ]

    for cb in custom_callbacks:
        if not CPP_NAME.fullmatch(cb):
            errors.append(f"{source}: invalid custom callback name {cb!r}")
            continue
        lines.append(
            f"static bool {cb}(ArkLuaCallContext* call, const char* caller_mod_id, "
            "const ArkValue* args, size_t argc, void* user_data);"
        )
    if custom_callbacks:
        lines.append("")

    seen_codecs: set[str] = set()
    for enc in encoders:
        if enc["name"] in seen_codecs:
            errors.append(f"{source}: duplicate codec name {enc['name']!r}")
            continue
        seen_codecs.add(enc["name"])
        try:
            lines.extend(render_ext_encoder(enc))
        except (KeyError, TypeError, ValueError) as exc:
            errors.append(f"{source}: invalid encoder {enc.get('name')!r}: {exc}")

    for dec in decoders:
        if dec["name"] in seen_codecs:
            errors.append(f"{source}: duplicate codec name {dec['name']!r}")
            continue
        seen_codecs.add(dec["name"])
        try:
            lines.extend(render_ext_decoder(dec))
        except (KeyError, TypeError, ValueError) as exc:
            errors.append(f"{source}: invalid decoder {dec.get('name')!r}: {exc}")

    for callback, (binding, bridge) in wrappers.items():
        try:
            lines.extend(render_ext_wrapper(callback, binding, bridge))
        except (KeyError, TypeError, ValueError) as exc:
            errors.append(f"{source}: invalid extension binding for {callback}: {exc}")

    for group in registrations:
        lines.extend(group)

    return "\n".join(lines), errors
