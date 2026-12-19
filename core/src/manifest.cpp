#include "ark/core/manifest.hpp"

#include <algorithm>
#include <cctype>
#include <queue>
#include <unordered_map>

namespace ark::core {

namespace {

bool parse_u32(std::string_view s, uint32_t& out) {
    if (s.empty()) return false;
    uint64_t val = 0;
    for (char c : s) {
        if (!std::isdigit(static_cast<unsigned char>(c))) return false;
        val = val * 10 + static_cast<uint64_t>(c - '0');
        if (val > 0xFFFFFFFFull) return false;
    }
    out = static_cast<uint32_t>(val);
    return true;
}

std::optional<SemVer> parse_relaxed_semver(std::string_view text, bool* out_had_patch = nullptr) {
    if (!text.empty() && (text.front() == 'v' || text.front() == 'V')) {
        text.remove_prefix(1);
    }
    if (text.empty()) return std::nullopt;

    const size_t dash = text.find('-');
    if (dash != std::string_view::npos) {
        text = text.substr(0, dash);
    }

    const size_t dot1 = text.find('.');
    if (dot1 == std::string_view::npos) return std::nullopt;
    const size_t dot2 = text.find('.', dot1 + 1);

    SemVer v{};
    if (!parse_u32(text.substr(0, dot1), v.major)) return std::nullopt;
    if (dot2 == std::string_view::npos) {
        if (!parse_u32(text.substr(dot1 + 1), v.minor)) return std::nullopt;
        v.patch = 0;
        if (out_had_patch) *out_had_patch = false;
        return v;
    }
    if (!parse_u32(text.substr(dot1 + 1, dot2 - dot1 - 1), v.minor)) return std::nullopt;
    if (!parse_u32(text.substr(dot2 + 1), v.patch)) return std::nullopt;
    if (out_had_patch) *out_had_patch = true;
    return v;
}

struct CapTableEntry {
    uint32_t flag;
    const char* name;
    const char* canonical_id;
};

constexpr CapTableEntry kCapTable[] = {
    {ARK_CAP_VFS_OVERLAY,      "vfs_overlay",      "ark.cap.vfs_overlay"},
    {ARK_CAP_HUD_OVERLAY,      "hud_overlay",      "ark.cap.hud_overlay"},
    {ARK_CAP_CUSTOM_CHART,     "custom_chart",     "ark.cap.custom_chart"},
    {ARK_CAP_TIMELINE_CONTROL, "timeline_control", "ark.cap.timeline_control"},
    {ARK_CAP_ANOMALY_VISUAL,   "anomaly_visual",   "ark.cap.anomaly_visual"},
    {ARK_CAP_STORY_SCRIPT,     "story_script",     "ark.cap.story_script"},
    {ARK_CAP_LOCAL_IPC,        "local_ipc",        "ark.cap.local_ipc"},
    {ARK_CAP_AUDIO_CONTROL,    "audio_control",    "ark.cap.audio_control"},
    {ARK_CAP_SONG_SELECT,      "song_select",      "ark.cap.song_select"},
    {ARK_CAP_NET_OBSERVE,      "net_observe",      "ark.cap.net_observe"},
    {ARK_CAP_NET_ROUTE,        "net_route",        "ark.cap.net_route"},
    {ARK_CAP_NATIVE_HOOK,      "native_hook",      "ark.cap.native_hook"},
    {ARK_CAP_PLATFORM_UI,      "platform_ui",      "ark.cap.platform_ui"},
    {ARK_CAP_FILE_IMPORT,      "file_import",      "ark.cap.file_import"},
    {ARK_CAP_COMMUNITY_SERVER, "community_server", "ark.cap.community_server"},
    {ARK_CAP_ENGINE_REFLECT,   "engine_reflect",   "ark.cap.engine_reflect"},
};

bool is_lower_snake_segment(std::string_view seg) noexcept {
    if (seg.empty()) return false;
    const unsigned char first = static_cast<unsigned char>(seg.front());
    if (!(first >= 'a' && first <= 'z')) return false;
    for (unsigned char c : seg) {
        const bool ok = (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_';
        if (!ok) return false;
    }
    return true;
}

bool is_valid_namespace_prefix(std::string_view ns) noexcept {
    if (ns.empty() || ns.size() > 64u) return false;
    size_t pos = 0;
    while (pos < ns.size()) {
        const size_t dot = ns.find('.', pos);
        const std::string_view seg = (dot == std::string_view::npos)
                                         ? ns.substr(pos)
                                         : ns.substr(pos, dot - pos);
        if (!is_lower_snake_segment(seg)) return false;
        if (dot == std::string_view::npos) break;
        pos = dot + 1;
    }
    return true;
}

} // namespace

std::optional<SemVer> SemVer::parse(std::string_view text) {
    if (!text.empty() && (text.front() == 'v' || text.front() == 'V')) {
        text.remove_prefix(1);
    }
    const size_t dot1 = text.find('.');
    if (dot1 == std::string_view::npos) return std::nullopt;
    const size_t dot2 = text.find('.', dot1 + 1);
    if (dot2 == std::string_view::npos) return std::nullopt;

    // Ignore optional pre-release suffix after '-'
    std::string_view patch_part = text.substr(dot2 + 1);
    const size_t dash = patch_part.find('-');
    if (dash != std::string_view::npos) {
        patch_part = patch_part.substr(0, dash);
    }

    SemVer v;
    if (!parse_u32(text.substr(0, dot1), v.major)) return std::nullopt;
    if (!parse_u32(text.substr(dot1 + 1, dot2 - dot1 - 1), v.minor)) return std::nullopt;
    if (!parse_u32(patch_part, v.patch)) return std::nullopt;
    return v;
}

int SemVer::compare(const SemVer& other) const noexcept {
    if (major != other.major) return major < other.major ? -1 : 1;
    if (minor != other.minor) return minor < other.minor ? -1 : 1;
    if (patch != other.patch) return patch < other.patch ? -1 : 1;
    return 0;
}

std::string SemVer::to_string() const {
    return std::to_string(major) + "." + std::to_string(minor) + "." + std::to_string(patch);
}

std::optional<SemVerRange> SemVerRange::parse(std::string_view expr) {
    auto trim = [](std::string_view s) {
        while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front()))) s.remove_prefix(1);
        while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) s.remove_suffix(1);
        return s;
    };

    expr = trim(expr);
    if (expr.empty()) return std::nullopt;

    SemVerRange range;
    range.raw = std::string(expr);

    // Tokenize by commas and/or whitespace; keep operator attached if user wrote ">= 0.5.0".
    std::vector<std::string> tokens;
    size_t i = 0;
    while (i < expr.size()) {
        while (i < expr.size() && (std::isspace(static_cast<unsigned char>(expr[i])) || expr[i] == ',')) {
            ++i;
        }
        if (i >= expr.size()) break;
        const size_t start = i;
        while (i < expr.size() && !std::isspace(static_cast<unsigned char>(expr[i])) && expr[i] != ',') {
            ++i;
        }
        std::string tok(expr.substr(start, i - start));
        if (!tokens.empty() &&
            (tokens.back() == ">=" || tokens.back() == "<=" || tokens.back() == ">" ||
             tokens.back() == "<" || tokens.back() == "=" || tokens.back() == "==" ||
             tokens.back() == "^" || tokens.back() == "~")) {
            tokens.back() += tok;
        } else {
            tokens.push_back(std::move(tok));
        }
    }

    if (tokens.empty()) return std::nullopt;

    for (std::string_view tok : tokens) {
        if (tok == "*") {
            range.clauses.push_back(Clause{Op::Any, {}});
            continue;
        }
        if (tok.starts_with(">=")) {
            auto v = parse_relaxed_semver(tok.substr(2));
            if (!v) return std::nullopt;
            range.clauses.push_back(Clause{Op::Ge, *v});
        } else if (tok.starts_with("<=")) {
            auto v = parse_relaxed_semver(tok.substr(2));
            if (!v) return std::nullopt;
            range.clauses.push_back(Clause{Op::Le, *v});
        } else if (tok.starts_with("==")) {
            auto v = parse_relaxed_semver(tok.substr(2));
            if (!v) return std::nullopt;
            range.clauses.push_back(Clause{Op::Eq, *v});
        } else if (tok.starts_with(">")) {
            auto v = parse_relaxed_semver(tok.substr(1));
            if (!v) return std::nullopt;
            range.clauses.push_back(Clause{Op::Gt, *v});
        } else if (tok.starts_with("<")) {
            auto v = parse_relaxed_semver(tok.substr(1));
            if (!v) return std::nullopt;
            range.clauses.push_back(Clause{Op::Lt, *v});
        } else if (tok.starts_with("=")) {
            auto v = parse_relaxed_semver(tok.substr(1));
            if (!v) return std::nullopt;
            range.clauses.push_back(Clause{Op::Eq, *v});
        } else if (tok.starts_with("^")) {
            bool had_patch = false;
            auto v = parse_relaxed_semver(tok.substr(1), &had_patch);
            if (!v) return std::nullopt;
            range.clauses.push_back(Clause{Op::Ge, *v});
            SemVer upper{};
            if (v->major > 0) {
                upper = {v->major + 1, 0, 0};
            } else if (v->minor > 0 || !had_patch) {
                upper = {0, v->minor + 1, 0};
            } else {
                upper = {0, 0, v->patch + 1};
            }
            range.clauses.push_back(Clause{Op::Lt, upper});
        } else if (tok.starts_with("~")) {
            auto v = parse_relaxed_semver(tok.substr(1));
            if (!v) return std::nullopt;
            range.clauses.push_back(Clause{Op::Ge, *v});
            range.clauses.push_back(Clause{Op::Lt, SemVer{v->major, v->minor + 1, 0}});
        } else {
            auto v = parse_relaxed_semver(tok);
            if (!v) return std::nullopt;
            range.clauses.push_back(Clause{Op::Eq, *v});
        }
    }

    return range;
}

bool SemVerRange::matches(const SemVer& v) const noexcept {
    for (const auto& c : clauses) {
        switch (c.op) {
            case Op::Any: break;
            case Op::Eq:  if (v != c.version) return false; break;
            case Op::Gt:  if (!(v > c.version)) return false; break;
            case Op::Ge:  if (!(v >= c.version)) return false; break;
            case Op::Lt:  if (!(v < c.version)) return false; break;
            case Op::Le:  if (!(v <= c.version)) return false; break;
        }
    }
    return true;
}

bool SemVerRange::targets_pre_1_0() const noexcept {
    if (clauses.empty()) return false;
    bool has_upper_below_1 = false;
    bool has_any_non_any = false;
    for (const auto& c : clauses) {
        if (c.op == Op::Any) continue;
        has_any_non_any = true;
        if (c.op == Op::Eq && c.version.major == 0) return true;
        if ((c.op == Op::Lt || c.op == Op::Le) &&
            (c.version.major == 0 || (c.op == Op::Lt && c.version == SemVer{1, 0, 0}))) {
            has_upper_below_1 = true;
        }
    }
    return has_any_non_any && has_upper_below_1;
}

std::optional<uint32_t> ModManifest::parse_abi_version(std::string_view text) noexcept {
    while (!text.empty() && std::isspace(static_cast<unsigned char>(text.front()))) text.remove_prefix(1);
    while (!text.empty() && std::isspace(static_cast<unsigned char>(text.back()))) text.remove_suffix(1);
    const auto parsed = parse_relaxed_semver(text);
    if (!parsed || parsed->major == 0 || parsed->major > 0xFFFFu || parsed->minor > 0xFFFFu) {
        return std::nullopt;
    }
    return ARK_API_MAKE_VERSION(parsed->major, parsed->minor);
}

std::optional<ModCategory> ModManifest::parse_mod_category(std::string_view text) noexcept {
    while (!text.empty() && std::isspace(static_cast<unsigned char>(text.front()))) text.remove_prefix(1);
    while (!text.empty() && std::isspace(static_cast<unsigned char>(text.back()))) text.remove_suffix(1);
    if (text.empty()) return std::nullopt;
    std::string upper;
    upper.reserve(text.size());
    for (unsigned char c : text) {
        upper.push_back((c >= 'a' && c <= 'z') ? static_cast<char>(c - 'a' + 'A') : static_cast<char>(c));
    }
    if (upper == "HACK" || text == "作弊") return ModCategory::Hack;
    if (upper == "FUN"  || text == "功能") return ModCategory::Fun;
    if (upper == "FIX"  || text == "修复") return ModCategory::Fix;
    if (upper == "HELP" || text == "辅助") return ModCategory::Help;
    if (upper == "VIS"  || text == "视觉") return ModCategory::Vis;
    return std::nullopt;
}

std::string_view ModManifest::mod_category_code(ModCategory cat) noexcept {
    switch (cat) {
        case ModCategory::Hack: return "HACK";
        case ModCategory::Fun:  return "FUN";
        case ModCategory::Fix:  return "FIX";
        case ModCategory::Help: return "HELP";
        case ModCategory::Vis:  return "VIS";
        case ModCategory::Edit: return "EDIT";
        case ModCategory::Unspecified: break;
    }
    return "VIS";
}

std::string_view ModManifest::mod_category_label(ModCategory cat) noexcept {
    switch (cat) {
        case ModCategory::Hack: return "作弊";
        case ModCategory::Fun:  return "功能";
        case ModCategory::Fix:  return "修复";
        case ModCategory::Help: return "辅助";
        case ModCategory::Vis:  return "视觉";
        case ModCategory::Edit: return "修改";
        case ModCategory::Unspecified: break;
    }
    return "视觉";
}

ModCategory ModManifest::effective_declared_category() const noexcept {
    if (mod_type != ModCategory::Unspecified && mod_type != ModCategory::Edit) {
        return mod_type;
    }
    constexpr uint32_t kSandboxCaps =
        ARK_CAP_CUSTOM_CHART | ARK_CAP_TIMELINE_CONTROL | ARK_CAP_ANOMALY_VISUAL |
        ARK_CAP_NATIVE_HOOK;
    if ((capabilities & kSandboxCaps) != 0) {
        return ModCategory::Fun;
    }
    return ModCategory::Vis;
}

bool ModManifest::effective_declared_sandbox() const noexcept {
    if (declared_sandbox.has_value()) {
        return *declared_sandbox;
    }
    if (mod_type == ModCategory::Hack) {
        return true;
    }
    constexpr uint32_t kSandboxCaps =
        ARK_CAP_CUSTOM_CHART | ARK_CAP_TIMELINE_CONTROL | ARK_CAP_ANOMALY_VISUAL |
        ARK_CAP_NATIVE_HOOK;
    return (capabilities & kSandboxCaps) != 0;
}

ModSandboxPolicyResult ModManifest::evaluate_sandbox_policy(bool server_is_official,
                                                            bool runtime_high_risk_edit,
                                                            std::string_view edit_reason) const {
    ModSandboxPolicyResult res{};
    res.declared_type = effective_declared_category();
    res.sandbox_declared = effective_declared_sandbox();
    res.high_risk_edit = runtime_high_risk_edit || high_risk_edit_declared;
    res.display_type = res.high_risk_edit ? ModCategory::Edit : res.declared_type;

    if (res.declared_type == ModCategory::Hack) {
        res.sandbox_enforced = true;
        res.risk_warning = res.high_risk_edit || server_is_official;
        if (res.high_risk_edit) {
            res.risk_reason = edit_reason.empty()
                ? "高风险判定/上传包修改操作 (EDIT)，且声明为作弊类，强制沙盒隔离"
                : std::string(edit_reason);
        } else if (server_is_official) {
            res.risk_reason = "作弊类 Mod (HACK) 在官方服与社区服均强制启用沙盒隔离";
        }
        return res;
    }

    if (res.high_risk_edit) {
        res.sandbox_enforced = server_is_official ? true : res.sandbox_declared;
        res.risk_warning = true;
        res.risk_reason = edit_reason.empty()
            ? (server_is_official
                   ? "检测到判定/上传数据包修改 (EDIT)，官方服已强制沙盒隔离"
                   : "检测到判定/上传数据包修改 (EDIT)，社区服按声明开关运行，请注意风险")
            : std::string(edit_reason);
        return res;
    }

    res.sandbox_enforced = res.sandbox_declared;
    if (res.declared_type == ModCategory::Fun ||
        res.declared_type == ModCategory::Fix ||
        res.declared_type == ModCategory::Help) {
        res.risk_warning = server_is_official;
        if (res.risk_warning) {
            res.risk_reason = std::string("官方服启用 ") +
                              std::string(mod_category_label(res.declared_type)) +
                              "类 Mod (" + std::string(mod_category_code(res.declared_type)) +
                              ") 存在风险提醒";
        }
    } else {
        // VIS: no risk warning on either official or community server
        res.risk_warning = false;
    }
    return res;
}

uint32_t ModManifest::parse_capability_name(std::string_view name) noexcept {
    for (const auto& entry : kCapTable) {
        if (name == entry.name) return entry.flag;
    }
    return ARK_CAP_NONE;
}

std::vector<std::string> ModManifest::capability_names(uint32_t mask) {
    std::vector<std::string> out;
    for (const auto& entry : kCapTable) {
        if ((mask & entry.flag) != 0) {
            out.emplace_back(entry.name);
        }
    }
    return out;
}

std::string_view ModManifest::capability_id_for_flag(uint32_t single_flag) noexcept {
    if (single_flag == ARK_CAP_NONE) return {};
    for (const auto& entry : kCapTable) {
        if (entry.flag == single_flag) return entry.canonical_id;
    }
    return {};
}

uint32_t ModManifest::parse_capability_id_to_flag(std::string_view name_or_id) noexcept {
    for (const auto& entry : kCapTable) {
        if (name_or_id == entry.name || name_or_id == entry.canonical_id) {
            return entry.flag;
        }
    }
    return ARK_CAP_NONE;
}

bool ModManifest::is_valid_capability_id(std::string_view id) noexcept {
    if (id.empty() || id.size() > 128u) return false;
    if (id.starts_with("ark.cap.")) {
        for (const auto& entry : kCapTable) {
            if (id == entry.canonical_id) return true;
        }
        return false;
    }
    if (const size_t colon = id.find(':'); colon != std::string_view::npos) {
        if (id.find(':', colon + 1) != std::string_view::npos) return false;
        const std::string_view ns = id.substr(0, colon);
        const std::string_view cap = id.substr(colon + 1);
        return ns != "ark" && is_valid_namespace_prefix(ns) && is_lower_snake_segment(cap);
    }
    const size_t cap_mid = id.find(".cap.");
    if (cap_mid != std::string_view::npos && cap_mid > 0) {
        const std::string_view ns = id.substr(0, cap_mid);
        const std::string_view cap = id.substr(cap_mid + 5);
        return ns != "ark" && is_valid_namespace_prefix(ns) && is_lower_snake_segment(cap);
    }
    return false;
}

std::string ModManifest::normalize_capability_id(std::string_view name_or_id) {
    for (const auto& entry : kCapTable) {
        if (name_or_id == entry.name || name_or_id == entry.canonical_id) {
            return std::string(entry.canonical_id);
        }
    }
    if (is_valid_capability_id(name_or_id)) {
        return std::string(name_or_id);
    }
    return {};
}

std::vector<std::string> ModManifest::capability_ids_from_mask(uint32_t mask) {
    std::vector<std::string> out;
    for (const auto& entry : kCapTable) {
        if ((mask & entry.flag) != 0) {
            out.emplace_back(entry.canonical_id);
        }
    }
    return out;
}

bool ModManifest::is_high_risk_capability_id(std::string_view name_or_id) noexcept {
    const uint32_t flag = parse_capability_id_to_flag(name_or_id);
    return (flag & kHighRiskCapabilities) != 0;
}

bool ModManifest::is_offline_sandbox_capability_id(std::string_view name_or_id) noexcept {
    constexpr uint32_t kSandboxCaps =
        ARK_CAP_CUSTOM_CHART | ARK_CAP_TIMELINE_CONTROL | ARK_CAP_ANOMALY_VISUAL |
        ARK_CAP_NATIVE_HOOK;
    const uint32_t flag = parse_capability_id_to_flag(name_or_id);
    return (flag & kSandboxCaps) != 0;
}

bool ModManifest::has_capability_id(std::string_view name_or_id) const noexcept {
    const uint32_t flag = parse_capability_id_to_flag(name_or_id);
    if (flag != ARK_CAP_NONE && (capabilities & flag) == flag) {
        return true;
    }
    for (const auto& entry : kCapTable) {
        if (name_or_id == entry.name) {
            name_or_id = entry.canonical_id;
            break;
        }
    }
    for (const auto& cap_id : capability_ids) {
        if (cap_id == name_or_id) return true;
    }
    return false;
}

std::vector<std::string> ModManifest::effective_capability_ids() const {
    std::vector<std::string> out = capability_ids_from_mask(capabilities);
    for (const auto& raw : capability_ids) {
        std::string norm = normalize_capability_id(raw);
        if (!norm.empty()) {
            out.push_back(std::move(norm));
        }
    }
    std::sort(out.begin(), out.end());
    out.erase(std::unique(out.begin(), out.end()), out.end());
    return out;
}

LoadPlan ModResolver::resolve(const std::vector<ModManifest>& manifests,
                              SemVer loader_api_version,
                              uint32_t provided_abi,
                              bool server_is_official) {
    LoadPlan plan;

    std::unordered_map<std::string, size_t> id_to_idx;
    for (size_t i = 0; i < manifests.size(); ++i) {
        const auto& m = manifests[i];
        if (m.id.empty()) {
            plan.errors.push_back("Encountered mod manifest with empty id");
            continue;
        }
        if (!id_to_idx.emplace(m.id, i).second) {
            plan.errors.push_back("Duplicate mod id: " + m.id);
        }
        if (m.loader_api_range && !m.loader_api_range->matches(loader_api_version)) {
            plan.errors.push_back(
                "Mod '" + m.id + "' requires loader_api '" + m.loader_api +
                "' (current " + loader_api_version.to_string() + ")");
        } else if (m.manifest_version >= 2 && m.experimental_apis && loader_api_version.major >= 1) {
            plan.warnings.push_back(
                "Mod '" + m.id + "' opts into experimental Lua APIs (stability=experimental, ADR-003) "
                "which may change in future 1.x minor releases");
        }
        if (m.abi_min_packed.has_value()) {
            if (!ModManifest::is_abi_compatible(*m.abi_min_packed, provided_abi)) {
                plan.errors.push_back(
                    "Mod '" + m.id + "' requires abi_min '" + m.abi_min +
                    "' (current " + std::to_string(ARK_API_VERSION_MAJOR_OF(provided_abi)) + "." +
                    std::to_string(ARK_API_VERSION_MINOR_OF(provided_abi)) + ")");
            }
        }
    }

    if (!plan.errors.empty()) return plan;

    const size_t n = manifests.size();
    std::vector<std::vector<size_t>> adj(n);
    std::vector<size_t> indegree(n, 0);

    for (size_t i = 0; i < n; ++i) {
        for (const auto& dep : manifests[i].dependencies) {
            auto it = id_to_idx.find(dep.id);
            if (it == id_to_idx.end()) {
                plan.errors.push_back("Mod '" + manifests[i].id + "' missing dependency '" + dep.id + "'");
                continue;
            }
            const auto& target = manifests[it->second];
            if (!dep.accepts(target.version)) {
                plan.errors.push_back("Mod '" + manifests[i].id + "' requires '" + dep.id + "' >= min version");
                continue;
            }
            adj[it->second].push_back(i);
            ++indegree[i];
        }
        for (const auto& inc : manifests[i].incompatibilities) {
            auto it = id_to_idx.find(inc.id);
            if (it == id_to_idx.end() || it->second == i) continue;
            const auto& target = manifests[it->second];
            if (inc.matches_version(target.version)) {
                std::string msg = "Mod '" + manifests[i].id + "' is incompatible with '" +
                                  target.id + "' v" + target.version.to_string();
                if (!inc.reason.empty()) msg += ": " + inc.reason;
                plan.errors.push_back(std::move(msg));
            }
        }
    }

    if (!plan.errors.empty()) return plan;

    // Deterministic Kahn topological sort ordered by (priority ascending -> id lexical)
    auto cmp = [&](size_t a, size_t b) {
        if (manifests[a].priority != manifests[b].priority) {
            return manifests[a].priority > manifests[b].priority; // Lower priority loads first
        }
        return manifests[a].id > manifests[b].id;
    };
    std::priority_queue<size_t, std::vector<size_t>, decltype(cmp)> ready(cmp);

    for (size_t i = 0; i < n; ++i) {
        if (indegree[i] == 0) ready.push(i);
    }

    plan.ordered_mods.reserve(n);
    while (!ready.empty()) {
        const size_t cur = ready.top();
        ready.pop();
        plan.ordered_mods.push_back(manifests[cur]);
        if (manifests[cur].requires_offline_sandbox(server_is_official)) {
            plan.offline_sandbox_required = true;
        }
        for (size_t next : adj[cur]) {
            if (--indegree[next] == 0) {
                ready.push(next);
            }
        }
    }

    if (plan.ordered_mods.size() != n) {
        plan.ordered_mods.clear();
        plan.errors.push_back("Dependency cycle detected among mods");
    }

    return plan;
}

PartialLoadPlan ModResolver::resolve_partial(const std::vector<ModManifest>& manifests,
                                             const std::vector<ProvidedDependency>& provided_deps,
                                             SemVer loader_api_version,
                                             uint32_t provided_abi,
                                             bool server_is_official) {
    PartialLoadPlan plan;

    std::unordered_map<std::string, ProvidedDependency> provided_map;
    provided_map.reserve(provided_deps.size());
    for (const auto& dep : provided_deps) {
        if (!dep.id.empty()) {
            provided_map.try_emplace(dep.id, dep);
        }
    }

    const size_t n = manifests.size();
    std::vector<bool> valid(n, true);
    std::vector<std::string> reject_reason(n);
    std::unordered_map<std::string, size_t> id_to_idx;
    id_to_idx.reserve(n);

    for (size_t i = 0; i < n; ++i) {
        const auto& m = manifests[i];
        if (m.id.empty()) {
            valid[i] = false;
            reject_reason[i] = "Encountered mod manifest with empty id";
            continue;
        }
        if (!id_to_idx.emplace(m.id, i).second) {
            valid[i] = false;
            reject_reason[i] = "Duplicate mod id: " + m.id;
            continue;
        }
        if (m.loader_api_range && !m.loader_api_range->matches(loader_api_version)) {
            valid[i] = false;
            reject_reason[i] =
                "Mod '" + m.id + "' requires loader_api '" + m.loader_api +
                "' (current " + loader_api_version.to_string() + ")";
            continue;
        }
        if (m.abi_min_packed.has_value() &&
            !ModManifest::is_abi_compatible(*m.abi_min_packed, provided_abi)) {
            valid[i] = false;
            reject_reason[i] =
                "Mod '" + m.id + "' requires abi_min '" + m.abi_min +
                "' (current " + std::to_string(ARK_API_VERSION_MAJOR_OF(provided_abi)) + "." +
                std::to_string(ARK_API_VERSION_MINOR_OF(provided_abi)) + ")";
            continue;
        }
        if (m.manifest_version >= 2 && m.experimental_apis && loader_api_version.major >= 1) {
            plan.warnings.push_back(
                "Mod '" + m.id + "' opts into experimental Lua APIs (stability=experimental, ADR-003) "
                "which may change in future 1.x minor releases");
        }
    }

    // Iteratively prune any mod whose declared dependency is missing, below min_version,
    // inactive on the host, incompatible with another active mod/provider, or transitively rejected.
    bool pruned_any = true;
    while (pruned_any) {
        pruned_any = false;
        // First check incompatibilities against active provided deps and other valid candidate mods.
        std::vector<std::pair<size_t, std::string>> newly_conflicted;
        for (size_t i = 0; i < n; ++i) {
            if (!valid[i]) continue;
            for (const auto& inc : manifests[i].incompatibilities) {
                if (const auto it = id_to_idx.find(inc.id); it != id_to_idx.end()) {
                    const size_t other_idx = it->second;
                    if (other_idx != i && valid[other_idx] &&
                        inc.matches_version(manifests[other_idx].version)) {
                        std::string msg = "Incompatible with '" + manifests[other_idx].id + "' v" +
                                          manifests[other_idx].version.to_string();
                        if (!inc.reason.empty()) msg += ": " + inc.reason;
                        newly_conflicted.emplace_back(i, std::move(msg));
                        break;
                    }
                } else if (const auto pit = provided_map.find(inc.id); pit != provided_map.end()) {
                    const auto& prov = pit->second;
                    if (prov.active && inc.matches_version(prov.version)) {
                        std::string msg = "Incompatible with active '" + prov.id + "' v" +
                                          prov.version.to_string();
                        if (!inc.reason.empty()) msg += ": " + inc.reason;
                        newly_conflicted.emplace_back(i, std::move(msg));
                        break;
                    }
                }
            }
        }
        for (auto& [idx, reason] : newly_conflicted) {
            if (valid[idx]) {
                valid[idx] = false;
                reject_reason[idx] = std::move(reason);
                pruned_any = true;
            }
        }
        for (size_t i = 0; i < n; ++i) {
            if (!valid[i]) continue;
            for (const auto& dep : manifests[i].dependencies) {
                if (const auto it = id_to_idx.find(dep.id); it != id_to_idx.end()) {
                    const size_t dep_idx = it->second;
                    if (!valid[dep_idx]) {
                        valid[i] = false;
                        reject_reason[i] =
                            "Required dependency '" + dep.id + "' unavailable (" + reject_reason[dep_idx] + ")";
                        pruned_any = true;
                        break;
                    }
                    if (!dep.accepts(manifests[dep_idx].version)) {
                        valid[i] = false;
                        reject_reason[i] =
                            "Required dependency '" + dep.id + "' version " +
                            manifests[dep_idx].version.to_string() + (dep.range ? " does not meet required " : " < required ") +
                            dep.requirement();
                        pruned_any = true;
                        break;
                    }
                } else if (const auto pit = provided_map.find(dep.id); pit != provided_map.end()) {
                    const auto& prov = pit->second;
                    if (!prov.active) {
                        valid[i] = false;
                        reject_reason[i] = prov.unavailable_reason.empty()
                            ? ("Required dependency '" + dep.id + "' is not active")
                            : ("Required dependency '" + dep.id + "' unavailable (" + prov.unavailable_reason + ")");
                        pruned_any = true;
                        break;
                    }
                    if (!dep.accepts(prov.version)) {
                        valid[i] = false;
                        reject_reason[i] =
                            "Required dependency '" + dep.id + "' version " +
                            prov.version.to_string() + (dep.range ? " does not meet required " : " < required ") +
                            dep.requirement();
                        pruned_any = true;
                        break;
                    }
                } else {
                    valid[i] = false;
                    reject_reason[i] = "Missing required dependency '" + dep.id + "'";
                    pruned_any = true;
                    break;
                }
            }
        }
    }

    // Deterministic Kahn topological sort among valid batch mods (priority ascending -> id lexical).
    std::vector<std::vector<size_t>> adj(n);
    std::vector<size_t> indegree(n, 0);
    for (size_t i = 0; i < n; ++i) {
        if (!valid[i]) continue;
        for (const auto& dep : manifests[i].dependencies) {
            if (const auto it = id_to_idx.find(dep.id); it != id_to_idx.end() && valid[it->second]) {
                adj[it->second].push_back(i);
                ++indegree[i];
            }
        }
    }

    auto cmp = [&](size_t a, size_t b) {
        if (manifests[a].priority != manifests[b].priority) {
            return manifests[a].priority > manifests[b].priority;
        }
        return manifests[a].id > manifests[b].id;
    };
    std::priority_queue<size_t, std::vector<size_t>, decltype(cmp)> ready(cmp);
    size_t valid_count = 0;
    for (size_t i = 0; i < n; ++i) {
        if (!valid[i]) continue;
        ++valid_count;
        if (indegree[i] == 0) ready.push(i);
    }

    std::vector<bool> emitted(n, false);
    plan.ordered_mods.reserve(valid_count);
    while (!ready.empty()) {
        const size_t cur = ready.top();
        ready.pop();
        emitted[cur] = true;
        plan.ordered_mods.push_back(manifests[cur]);
        if (manifests[cur].requires_offline_sandbox(server_is_official)) {
            plan.offline_sandbox_required = true;
        }
        for (const size_t next : adj[cur]) {
            if (--indegree[next] == 0) {
                ready.push(next);
            }
        }
    }

    for (size_t i = 0; i < n; ++i) {
        if (valid[i] && !emitted[i]) {
            valid[i] = false;
            reject_reason[i] = "Dependency cycle detected involving '" + manifests[i].id + "'";
        }
        if (!valid[i]) {
            plan.rejected_mods.push_back(RejectedMod{manifests[i].id, reject_reason[i]});
        }
    }

    return plan;
}

} // namespace ark::core
