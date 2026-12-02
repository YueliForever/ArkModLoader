#include "mod_discovery/mod_scanner.hpp"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>

#include "data/json.hpp"

namespace ark::runtime {

namespace {

std::string join_path(std::string_view base, std::string_view rel) {
    if (rel.empty()) return std::string(base);
    if (base.empty()) return std::string(rel);
    if (!rel.empty() && (rel.front() == '/' || rel.front() == '\\')) return std::string(rel);
    std::string out(base);
    while (!out.empty() && (out.back() == '/' || out.back() == '\\')) out.pop_back();
    out.push_back('/');
    out.append(rel);
    return out;
}

bool is_snake_capability_tag(std::string_view s) noexcept {
    if (s.empty()) return false;
    const unsigned char first = static_cast<unsigned char>(s.front());
    if (!(first >= 'a' && first <= 'z')) return false;
    for (unsigned char c : s) {
        const bool ok = (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_';
        if (!ok) return false;
    }
    return true;
}

} // namespace

std::optional<DiscoveredMod> ModScanner::parse_manifest_json(
    std::string_view json_text,
    std::string_view mod_dir,
    std::string* out_error) {
    json::JsonVal root;
    std::string err;
    if (!json::MiniJsonParser(json_text).parse(root, &err) || !root.is_obj()) {
        if (out_error) *out_error = err.empty() ? "Root JSON must be an object" : err;
        return std::nullopt;
    }

    const auto* id_val = root.find("id");
    if (!id_val || !id_val->is_str() || id_val->as_str().empty()) {
        if (out_error) *out_error = "Missing required string field 'id'";
        return std::nullopt;
    }

    DiscoveredMod mod;
    mod.mod_dir = std::string(mod_dir);
    mod.manifest.id = id_val->as_str();

    if (const auto* name_val = root.find("name"); name_val && name_val->is_str()) {
        mod.manifest.name = name_val->as_str();
    } else {
        mod.manifest.name = mod.manifest.id;
    }

    if (const auto* ver_val = root.find("version"); ver_val && ver_val->is_str()) {
        auto parsed_v = core::SemVer::parse(ver_val->as_str());
        if (!parsed_v) {
            if (out_error) *out_error = "Invalid semver string in 'version'";
            return std::nullopt;
        }
        mod.manifest.version = *parsed_v;
    } else {
        mod.manifest.version = {0, 1, 0};
    }

    if (const auto* en_val = root.find("enabled"); en_val && en_val->is_bool()) {
        mod.enabled = en_val->as_bool();
    }

    if (const auto* pri_val = root.find("priority"); pri_val && pri_val->is_int()) {
        mod.manifest.priority = static_cast<int32_t>(pri_val->as_int());
    }

    const auto* script = root.find("entry_script");
    if (!script) {
        script = root.find("entry"); // Older example manifests used this name.
    }
    if (script && script->is_str() && !script->as_str().empty()) {
        mod.manifest.entry_script = join_path(mod_dir, script->as_str());
    }

    if (const auto* nat_val = root.find("native_entry")) {
        if (!nat_val->is_str() || nat_val->as_str().empty() ||
            !core::ModManifest::is_native_binary_path(nat_val->as_str())) {
            if (out_error) *out_error = "Field 'native_entry' must be a non-empty .so/.dll/.dylib path";
            return std::nullopt;
        }
        mod.manifest.native_entry = join_path(mod_dir, nat_val->as_str());
    }

    const auto* type_val = root.find("type");
    if (!type_val) type_val = root.find("mod_type");
    if (type_val) {
        if (!type_val->is_str()) {
            if (out_error) *out_error = "Field 'type' must be a string (HACK/FUN/FIX/HELP/VIS)";
            return std::nullopt;
        }
        const auto parsed_cat = core::ModManifest::parse_mod_category(type_val->as_str());
        if (!parsed_cat) {
            if (out_error) {
                *out_error = "Invalid mod 'type': '" + type_val->as_str() + "' (expected HACK/FUN/FIX/HELP/VIS)";
            }
            return std::nullopt;
        }
        mod.manifest.mod_type = *parsed_cat;
    }

    if (const auto* sb_val = root.find("sandbox")) {
        if (sb_val->is_bool()) {
            mod.manifest.declared_sandbox = sb_val->as_bool();
        } else if (sb_val->is_str()) {
            std::string lower = sb_val->as_str();
            std::transform(lower.begin(), lower.end(), lower.begin(),
                           [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            if (lower == "offline" || lower == "on" || lower == "true") {
                mod.manifest.declared_sandbox = true;
            } else if (lower == "standard" || lower == "off" || lower == "false") {
                mod.manifest.declared_sandbox = false;
            } else {
                if (out_error) {
                    *out_error = "Invalid 'sandbox' value: '" + sb_val->as_str() +
                                 "' (expected boolean or 'offline'/'standard')";
                }
                return std::nullopt;
            }
        } else {
            if (out_error) *out_error = "Field 'sandbox' must be a boolean or 'offline'/'standard'";
            return std::nullopt;
        }
    }

    if (const auto* asset_val = root.find("asset_root"); asset_val && asset_val->is_str()) {
        if (!asset_val->as_str().empty()) {
            mod.manifest.asset_root = join_path(mod_dir, asset_val->as_str());
        }
    } else if (!mod_dir.empty()) {
        // Default convention: <mod_dir>/assets
        mod.manifest.asset_root = join_path(mod_dir, "assets");
    }

    if (const auto* mv_val = root.find("manifest_version")) {
        if (!mv_val->is_int() || (mv_val->as_int() != 1 && mv_val->as_int() != 2 && mv_val->as_int() != 3)) {
            if (out_error) *out_error = "Unsupported 'manifest_version' (expected 1, 2, or 3)";
            return std::nullopt;
        }
        mod.manifest.manifest_version = static_cast<uint32_t>(mv_val->as_int());
    }

    if (const auto* la_val = root.find("loader_api")) {
        if (!la_val->is_str() || la_val->as_str().empty()) {
            if (out_error) *out_error = "Field 'loader_api' must be a non-empty SemVer range string";
            return std::nullopt;
        }
        const std::string la_str = la_val->as_str();
        auto range = core::SemVerRange::parse(la_str);
        if (!range) {
            if (out_error) *out_error = "Invalid SemVer range in 'loader_api': " + la_str;
            return std::nullopt;
        }
        mod.manifest.loader_api = la_str;
        mod.manifest.loader_api_range = std::move(*range);
    }

    auto parse_cap_array = [&](const char* field_name, bool strict_unknown, bool allow_extensible_ids) -> bool {
        const auto* arr_val = root.find(field_name);
        if (!arr_val) return true;
        if (!arr_val->is_arr()) {
            if (out_error) *out_error = std::string("Field '") + field_name + "' must be an array";
            return false;
        }
        for (const auto& elem : *arr_val->as_arr()) {
            if (!elem.is_str()) {
                if (strict_unknown) {
                    if (out_error) *out_error = std::string("Non-string entry in '") + field_name + "'";
                    return false;
                }
                continue;
            }
            const std::string name = elem.as_str();
            const uint32_t flag = core::ModManifest::parse_capability_id_to_flag(name);
            if (flag != ARK_CAP_NONE) {
                mod.manifest.capabilities |= flag;
                const std::string_view cid = core::ModManifest::capability_id_for_flag(flag);
                if (!cid.empty()) mod.manifest.capability_ids.emplace_back(cid);
                continue;
            }
            if (allow_extensible_ids && core::ModManifest::is_valid_capability_id(name)) {
                mod.manifest.capability_ids.push_back(name);
                continue;
            }
            if (strict_unknown) {
                if (out_error) {
                    *out_error = "Unknown permission '" + name + "' in Manifest v" +
                                 std::to_string(mod.manifest.manifest_version);
                }
                return false;
            }
        }
        return true;
    };

    const bool strict_v2 = mod.manifest.manifest_version >= 2;
    const bool allow_ext_in_perms = mod.manifest.manifest_version >= 3;
    if (!parse_cap_array("capabilities", strict_v2, allow_ext_in_perms)) return std::nullopt;
    if (!parse_cap_array("permissions", strict_v2, allow_ext_in_perms)) return std::nullopt;
    if (!parse_cap_array("capability_ids", true, true)) return std::nullopt;
    mod.manifest.permissions = core::ModManifest::capability_names(mod.manifest.capabilities);
    mod.manifest.capability_ids = mod.manifest.effective_capability_ids();

    if (const auto* exp_val = root.find("experimental_apis")) {
        if (!exp_val->is_bool()) {
            if (strict_v2) {
                if (out_error) *out_error = "Field 'experimental_apis' must be a boolean in Manifest v2";
                return std::nullopt;
            }
        } else {
            mod.manifest.experimental_apis = exp_val->as_bool();
        }
    }

    auto add_dependency = [&](std::string dep_id, core::SemVer min_ver) {
        if (dep_id.empty()) return;
        for (auto& existing : mod.manifest.dependencies) {
            if (existing.id == dep_id) {
                if (min_ver > existing.min_version) existing.min_version = min_ver;
                return;
            }
        }
        mod.manifest.dependencies.push_back(core::ModDependency{std::move(dep_id), min_ver});
    };

    if (const auto* deps_val = root.find("dependencies")) {
        if (deps_val->is_obj()) {
            for (const auto& [dep_id, dep_val] : *deps_val->as_obj()) {
                core::SemVer min_ver{0, 0, 0};
                if (dep_val.is_str()) {
                    if (auto sv = core::SemVer::parse(dep_val.as_str())) {
                        min_ver = *sv;
                    }
                }
                add_dependency(dep_id, min_ver);
            }
        } else if (strict_v2) {
            if (out_error) *out_error = "Field 'dependencies' must be an object";
            return std::nullopt;
        }
    }

    // Manifest v3: `depends` (array of mod IDs or {id: min_version} map)
    if (const auto* v3_deps = root.find("depends")) {
        if (v3_deps->is_arr()) {
            for (const auto& elem : *v3_deps->as_arr()) {
                if (!elem.is_str() || elem.as_str().empty()) {
                    if (out_error) *out_error = "Field 'depends' array entries must be non-empty strings";
                    return std::nullopt;
                }
                if (elem.as_str() == mod.manifest.id) {
                    if (out_error) *out_error = "Manifest cannot list itself in 'depends'";
                    return std::nullopt;
                }
                add_dependency(elem.as_str(), core::SemVer{0, 0, 0});
            }
        } else if (v3_deps->is_obj()) {
            for (const auto& [dep_id, dep_val] : *v3_deps->as_obj()) {
                if (dep_id.empty() || dep_id == mod.manifest.id) {
                    if (out_error) *out_error = "Invalid dependency id in 'depends'";
                    return std::nullopt;
                }
                core::SemVer min_ver{0, 0, 0};
                if (dep_val.is_str() && !dep_val.as_str().empty()) {
                    auto sv = core::SemVer::parse(dep_val.as_str());
                    if (!sv) {
                        if (out_error) *out_error = "Invalid SemVer in 'depends." + dep_id + "'";
                        return std::nullopt;
                    }
                    min_ver = *sv;
                }
                add_dependency(dep_id, min_ver);
            }
        } else {
            if (out_error) *out_error = "Field 'depends' must be an array or object";
            return std::nullopt;
        }
    }

    // Manifest v3: `abi_min` (e.g. "1.2" or "1.2.0")
    if (const auto* abi_val = root.find("abi_min")) {
        if (!abi_val->is_str() || abi_val->as_str().empty()) {
            if (out_error) *out_error = "Field 'abi_min' must be a non-empty version string";
            return std::nullopt;
        }
        const auto packed = core::ModManifest::parse_abi_version(abi_val->as_str());
        if (!packed) {
            if (out_error) *out_error = "Invalid C-ABI version in 'abi_min': " + abi_val->as_str();
            return std::nullopt;
        }
        mod.manifest.abi_min = abi_val->as_str();
        mod.manifest.abi_min_packed = *packed;
    }

    // Manifest v3: `required_binding_keys` (symbol:/vtable_slot:/struct_offset:/data_rva:/rtti:)
    if (const auto* bkeys_val = root.find("required_binding_keys")) {
        if (!bkeys_val->is_arr()) {
            if (out_error) *out_error = "Field 'required_binding_keys' must be an array";
            return std::nullopt;
        }
        for (const auto& elem : *bkeys_val->as_arr()) {
            if (!elem.is_str() || !core::ModManifest::is_valid_binding_key(elem.as_str())) {
                if (out_error) {
                    *out_error = "Invalid entry in 'required_binding_keys' (expected symbol:/vtable_slot:/struct_offset:/data_rva:/rtti:)";
                }
                return std::nullopt;
            }
            if (std::ranges::find(mod.manifest.required_binding_keys, elem.as_str()) ==
                mod.manifest.required_binding_keys.end()) {
                mod.manifest.required_binding_keys.push_back(elem.as_str());
            }
        }
    }

    // Manifest v3: `provided_capabilities` (snake_case host capability tags)
    if (const auto* pcaps_val = root.find("provided_capabilities")) {
        if (!pcaps_val->is_arr()) {
            if (out_error) *out_error = "Field 'provided_capabilities' must be an array";
            return std::nullopt;
        }
        for (const auto& elem : *pcaps_val->as_arr()) {
            if (!elem.is_str() || !is_snake_capability_tag(elem.as_str())) {
                if (out_error) *out_error = "Invalid capability tag in 'provided_capabilities' (expected snake_case)";
                return std::nullopt;
            }
            if (std::ranges::find(mod.manifest.provided_capabilities, elem.as_str()) ==
                mod.manifest.provided_capabilities.end()) {
                mod.manifest.provided_capabilities.push_back(elem.as_str());
            }
        }
    }

    // Manifest v3 optional bundled extension group ("presentation" | "play" | "ops")
    if (const auto* grp_val = root.find("extension_group")) {
        if (!grp_val->is_str() ||
            (grp_val->as_str() != "presentation" && grp_val->as_str() != "play" && grp_val->as_str() != "ops")) {
            if (out_error) *out_error = "Field 'extension_group' must be 'presentation', 'play', or 'ops'";
            return std::nullopt;
        }
        mod.manifest.extension_group = grp_val->as_str();
    }

    return mod;
}

std::vector<core::ModManifest> ModScanner::scan_directory(
    std::string_view mods_root_dir,
    std::vector<std::string>* out_warnings) {
    std::vector<core::ModManifest> out;
    namespace fs = std::filesystem;

    std::error_code ec;
    fs::path root(mods_root_dir);
    if (!fs::exists(root, ec) || !fs::is_directory(root, ec)) {
        return out;
    }

    constexpr int kMaxScanDepth = 6;
    auto should_skip_dir = [](const fs::path& p) -> bool {
        const std::string name = p.filename().string();
        if (name.empty()) return true;
        if (name[0] == '.') return true;
        if (name == "__MACOSX") return true;
        return false;
    };

    auto scan_recursive = [&](auto&& self, const fs::path& dir, int depth) -> void {
        if (depth > kMaxScanDepth) return;
        std::error_code dir_ec;
        std::vector<fs::path> subdirs;
        for (const auto& entry : fs::directory_iterator(dir, dir_ec)) {
            std::error_code ent_ec;
            if (entry.is_symlink(ent_ec)) continue;
            if (!entry.is_directory(ent_ec)) continue;
            if (should_skip_dir(entry.path())) continue;
            subdirs.push_back(entry.path());
        }
        std::sort(subdirs.begin(), subdirs.end());

        for (const auto& sub : subdirs) {
            std::error_code f_ec;
            const fs::path manifest_path = sub / "mod.json";
            if (fs::is_regular_file(manifest_path, f_ec)) {
                std::ifstream ifs(manifest_path, std::ios::binary);
                if (!ifs) {
                    if (out_warnings) out_warnings->push_back("Failed to open " + manifest_path.string());
                    continue;
                }
                std::ostringstream ss;
                ss << ifs.rdbuf();

                std::string parse_err;
                auto parsed = parse_manifest_json(ss.str(), sub.generic_string(), &parse_err);
                if (!parsed) {
                    if (out_warnings) {
                        out_warnings->push_back("Invalid manifest " + manifest_path.string() + ": " + parse_err);
                    }
                    continue;
                }
                if (!parsed->enabled) {
                    continue;
                }

                // Only keep asset_root if the directory actually exists on disk
                if (!parsed->manifest.asset_root.empty() &&
                    !fs::is_directory(fs::path(parsed->manifest.asset_root), f_ec)) {
                    parsed->manifest.asset_root.clear();
                }
                out.push_back(std::move(parsed->manifest));
                // Do not recurse inside a discovered mod directory (assets/subfolders belong to the mod)
                continue;
            }

            // Grouping/organization folder: recurse into nested subdirectories
            self(self, sub, depth + 1);
        }
    };

    scan_recursive(scan_recursive, root, 0);
    return out;
}

} // namespace ark::runtime
