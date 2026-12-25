#include "partner_archive.hpp"

#include <algorithm>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <unordered_set>

namespace ark_partners_ext {
namespace {

struct ScopedTempDir {
    std::filesystem::path path;
    ~ScopedTempDir() {
        if (!path.empty()) {
            std::error_code ec;
            std::filesystem::remove_all(path, ec);
        }
    }
};

bool has_forbidden_binary_magic(const std::filesystem::path& file) {
    std::ifstream ifs(file, std::ios::binary);
    if (!ifs) return false;
    unsigned char hdr[4]{};
    ifs.read(reinterpret_cast<char*>(hdr), 4);
    const auto n = ifs.gcount();
    if (n < 2) return false;
    // PE/MZ executable
    if (hdr[0] == 'M' && hdr[1] == 'Z') return true;
    if (n < 4) return false;
    // ELF binary
    if (hdr[0] == 0x7Fu && hdr[1] == 'E' && hdr[2] == 'L' && hdr[3] == 'F') return true;
    // Lua bytecode
    if (hdr[0] == 0x1Bu && hdr[1] == 'L' && hdr[2] == 'u' && hdr[3] == 'a') return true;
    // WebAssembly binary
    if (hdr[0] == 0x00u && hdr[1] == 'a' && hdr[2] == 's' && hdr[3] == 'm') return true;
    // Mach-O (32/64/fat/swapped)
    const uint32_t magic = static_cast<uint32_t>(hdr[0]) |
                           (static_cast<uint32_t>(hdr[1]) << 8) |
                           (static_cast<uint32_t>(hdr[2]) << 16) |
                           (static_cast<uint32_t>(hdr[3]) << 24);
    if (magic == 0xFEEDFACEu || magic == 0xCEFAEDFEu ||
        magic == 0xFEEDFACFu || magic == 0xCFFAEDFEu ||
        magic == 0xCAFEBABEu || magic == 0xBEBAFECA) {
        return true;
    }
    // Java class / DEX
    if (hdr[0] == 'd' && hdr[1] == 'e' && hdr[2] == 'x' && hdr[3] == '\n') return true;
    return false;
}

bool ends_with_ci(std::string_view s, std::string_view suffix) noexcept {
    if (s.size() < suffix.size()) return false;
    const size_t off = s.size() - suffix.size();
    for (size_t i = 0; i < suffix.size(); ++i) {
        char a = s[off + i];
        char b = suffix[i];
        if (a >= 'A' && a <= 'Z') a = static_cast<char>(a - 'A' + 'a');
        if (b >= 'A' && b <= 'Z') b = static_cast<char>(b - 'A' + 'a');
        if (a != b) return false;
    }
    return true;
}

std::string to_slash_path(const std::filesystem::path& rel) {
    std::string s = rel.generic_string();
    return s;
}

bool validate_record_asset_paths(const StoredPartnerRecord& rec,
                                 const std::filesystem::path& staging_dir,
                                 std::string* out_err) {
    auto check_opt_rel = [&](std::string_view rel, const char* label, bool must_exist) -> bool {
        if (rel.empty()) return true;
        if (!PartnerStore::is_safe_relative_asset_path(rel)) {
            if (out_err) *out_err = std::string("unsafe relative asset path for ") + label;
            return false;
        }
        if (PartnerStore::is_forbidden_executable_ext(rel)) {
            if (out_err) *out_err = std::string("forbidden executable extension for ") + label;
            return false;
        }
        if (must_exist) {
            std::error_code ec;
            if (!std::filesystem::is_regular_file(staging_dir / std::filesystem::path(rel), ec)) {
                if (out_err) *out_err = std::string("missing referenced asset file for ") + label + ": " + std::string(rel);
                return false;
            }
        }
        return true;
    };

    if (!check_opt_rel(rec.standing_art, "assets.standing", false)) return false;
    if (!check_opt_rel(rec.awakened_art, "assets.awakened", false)) return false;
    if (!check_opt_rel(rec.icon, "assets.icon", false)) return false;
    if (!check_opt_rel(rec.cutin_image, "assets.cutin_image", false)) return false;
    if (!check_opt_rel(rec.cutin_sfx, "assets.cutin_sfx", false)) return false;

    if (rec.dynamic_art.enabled && rec.dynamic_art.backend == "spine") {
        if (ends_with_ci(rec.dynamic_art.spine_model_rel, ".skel") ||
            ends_with_ci(rec.dynamic_art.spine_model_uncap_rel, ".skel")) {
            if (out_err) {
                *out_err = "Arcaea 7.3.1 built-in Spine 4.2.43 requires SkeletonJson (.json + .atlas); .skel archives cannot be loaded";
            }
            return false;
        }
        if (!rec.dynamic_art.spine_model_rel.empty() &&
            !check_opt_rel(rec.dynamic_art.spine_model_rel, "dynamic_art.spine.model", true)) {
            return false;
        }
        if (!rec.dynamic_art.spine_atlas_rel.empty() &&
            !check_opt_rel(rec.dynamic_art.spine_atlas_rel, "dynamic_art.spine.atlas", true)) {
            return false;
        }
    }

    for (const auto& [group, clips] : rec.voices) {
        for (const auto& clip : clips) {
            if (!check_opt_rel(clip, group.c_str(), false)) return false;
        }
    }
    return true;
}

} // namespace

void PartnerArchiveManager::bind(PartnerStore* store,
                                 const ArkPlatformBridgeAPI* platform,
                                 const ArkRuntimeServicesAPI* services) {
    store_ = store;
    platform_ = platform;
    services_ = services;
}

void PartnerArchiveManager::unbind() {
    store_ = nullptr;
    platform_ = nullptr;
    services_ = nullptr;
}

JsonValue PartnerArchiveManager::build_mod_consent_json(const ArkRuntimeServicesAPI* services,
                                                        std::string_view mod_id) {
    JsonValue obj = JsonValue::object();
    obj.obj_val["mod_id"] = JsonValue::string(std::string(mod_id));
    if (!services ||
        !ARK_API_HAS_FIELD(services, ArkRuntimeServicesAPI, manager_query_mod_consent_status) ||
        !services->manager_query_mod_consent_status || mod_id.empty()) {
        obj.obj_val["installed"] = JsonValue::boolean(false);
        obj.obj_val["enabled"] = JsonValue::boolean(false);
        obj.obj_val["loaded"] = JsonValue::boolean(false);
        obj.obj_val["awaiting_consent"] = JsonValue::boolean(false);
        obj.obj_val["requires_restart"] = JsonValue::boolean(false);
        obj.obj_val["quarantined"] = JsonValue::boolean(false);
        obj.obj_val["pending_permissions"] = JsonValue::array();
        return obj;
    }

    ArkModConsentStatus st{};
    st.struct_size = static_cast<uint32_t>(sizeof(ArkModConsentStatus));
    const std::string mid(mod_id);
    (void)services->manager_query_mod_consent_status(mid.c_str(), &st);

    obj.obj_val["installed"] = JsonValue::boolean(st.installed != 0);
    obj.obj_val["enabled"] = JsonValue::boolean(st.enabled != 0);
    obj.obj_val["loaded"] = JsonValue::boolean(st.loaded != 0);
    obj.obj_val["awaiting_consent"] = JsonValue::boolean(st.awaiting_consent != 0);
    obj.obj_val["requires_restart"] = JsonValue::boolean(st.requires_restart != 0);
    obj.obj_val["quarantined"] = JsonValue::boolean(st.quarantined != 0);
    obj.obj_val["capabilities"] = JsonValue::integer(st.capabilities);
    obj.obj_val["granted_capabilities"] = JsonValue::integer(st.granted_capabilities);
    obj.obj_val["high_risk_capabilities"] = JsonValue::integer(st.high_risk_capabilities);
    obj.obj_val["version"] = JsonValue::string(st.version);
    obj.obj_val["last_error"] = JsonValue::string(st.last_error);

    JsonValue perms = JsonValue::array();
    std::string_view psv(st.pending_permissions, strnlen(st.pending_permissions, sizeof(st.pending_permissions)));
    while (!psv.empty()) {
        const size_t comma = psv.find(',');
        const std::string_view tok = (comma == std::string_view::npos) ? psv : psv.substr(0, comma);
        if (!tok.empty()) perms.arr_val.push_back(JsonValue::string(std::string(tok)));
        if (comma == std::string_view::npos) break;
        psv.remove_prefix(comma + 1);
    }
    obj.obj_val["pending_permissions"] = std::move(perms);
    return obj;
}

bool PartnerArchiveManager::export_archive(std::string_view partner_id,
                                           std::string_view dst_zip_path,
                                           std::string& out_report_json,
                                           std::string* out_err) {
    if (!store_ || !store_->is_open()) {
        if (out_err) *out_err = "partner store not open";
        return false;
    }
    if (!platform_ || !ARK_API_HAS_FIELD(platform_, ArkPlatformBridgeAPI, create_zip_secure) ||
        !platform_->create_zip_secure) {
        if (out_err) *out_err = "create_zip_secure platform API unavailable";
        return false;
    }
    if (partner_id.empty() || dst_zip_path.empty()) {
        if (out_err) *out_err = "partner_id and dst_zip_path are required";
        return false;
    }

    const auto rec_opt = store_->get(partner_id);
    if (!rec_opt) {
        if (out_err) *out_err = "partner not found";
        return false;
    }
    StoredPartnerRecord export_rec = *rec_opt;
    // Strip absolute host paths if any exist so archives stay portable.
    auto strip_abs = [](std::string& p) {
        if (!p.empty() && !PartnerStore::is_safe_relative_asset_path(p)) p.clear();
    };
    strip_abs(export_rec.standing_art);
    strip_abs(export_rec.awakened_art);
    strip_abs(export_rec.icon);
    strip_abs(export_rec.cutin_image);
    strip_abs(export_rec.cutin_sfx);

    ScopedTempDir staging{};
    staging.path = store_->root_dir() / "_staging" /
                   ("export_" + export_rec.id + "_" + std::to_string(staging_seq_++));
    std::error_code ec;
    std::filesystem::remove_all(staging.path, ec);
    ec.clear();
    std::filesystem::create_directories(staging.path, ec);
    if (ec) {
        if (out_err) *out_err = "failed to create export staging directory: " + ec.message();
        return false;
    }

    // Write portable partner.json
    if (!PartnerStore::atomic_write_file(staging.path / "partner.json",
                                         json_serialize(PartnerStore::record_to_json(export_rec)),
                                         out_err)) {
        return false;
    }

    // Copy safe asset directories
    const auto src_dir = store_->partner_dir(export_rec.id);
    JsonValue manifest_files = JsonValue::array();

    auto record_file_entry = [&](const std::filesystem::path& file_path, const std::string& rel_str) {
        std::error_code sz_ec;
        const uint64_t sz = std::filesystem::file_size(file_path, sz_ec);
        JsonValue fobj = JsonValue::object();
        fobj.obj_val["path"] = JsonValue::string(rel_str);
        fobj.obj_val["size"] = JsonValue::integer(static_cast<int64_t>(sz));
        if (platform_->sha256_file) {
            char hex[65]{};
            char err_buf[128]{};
            const std::string fp = file_path.string();
            if (platform_->sha256_file(fp.c_str(), hex, err_buf, sizeof(err_buf)) != 0) {
                fobj.obj_val["sha256"] = JsonValue::string(hex);
            }
        }
        manifest_files.arr_val.push_back(std::move(fobj));
    };

    record_file_entry(staging.path / "partner.json", "partner.json");

    if (std::filesystem::is_directory(src_dir, ec)) {
        for (const auto& entry : std::filesystem::recursive_directory_iterator(src_dir, ec)) {
            if (ec) break;
            if (entry.is_symlink()) continue;
            if (!entry.is_regular_file()) continue;
            const auto rel = std::filesystem::relative(entry.path(), src_dir, ec);
            if (ec) continue;
            const std::string rel_str = to_slash_path(rel);
            if (rel_str == "partner.json" || rel_str == "partner.json.bak" || rel_str == "partner.json.tmp") continue;
            if (!PartnerStore::is_safe_relative_asset_path(rel_str)) continue;
            if (PartnerStore::is_forbidden_executable_ext(rel_str) || has_forbidden_binary_magic(entry.path())) {
                if (out_err) *out_err = "refusing to export forbidden executable file: " + rel_str;
                return false;
            }
            const auto dst = staging.path / rel;
            std::filesystem::create_directories(dst.parent_path(), ec);
            std::filesystem::copy_file(entry.path(), dst, std::filesystem::copy_options::overwrite_existing, ec);
            if (ec) {
                if (out_err) *out_err = "failed to stage asset file " + rel_str + ": " + ec.message();
                return false;
            }
            record_file_entry(dst, rel_str);
        }
    }

    JsonValue req_skills = JsonValue::array();
    std::unordered_set<std::string> seen_req;
    for (const auto& sb : export_rec.skill_bindings) {
        const std::string key = sb.mod_id + ":" + sb.skill_id;
        if (!seen_req.insert(key).second) continue;
        JsonValue s = JsonValue::object();
        s.obj_val["mod_id"] = JsonValue::string(sb.mod_id);
        s.obj_val["skill_id"] = JsonValue::string(sb.skill_id);
        req_skills.arr_val.push_back(std::move(s));
    }

    JsonValue meta = JsonValue::object();
    meta.obj_val["format"] = JsonValue::string("arkpartner");
    meta.obj_val["format_version"] = JsonValue::integer(1);
    meta.obj_val["partner_id"] = JsonValue::string(export_rec.id);
    meta.obj_val["partner_name"] = JsonValue::string(export_rec.name);
    meta.obj_val["files"] = std::move(manifest_files);
    meta.obj_val["required_skill_mods"] = req_skills;
    if (!PartnerStore::atomic_write_file(staging.path / "manifest_meta.json", json_serialize(meta), out_err)) {
        return false;
    }

    const std::string src_stage_str = staging.path.string();
    const std::string dst_zip_str(dst_zip_path);
    std::filesystem::create_directories(std::filesystem::path(dst_zip_str).parent_path(), ec);
    ec.clear();

    uint32_t file_count = 0;
    uint64_t total_bytes = 0;
    char err_buf[256]{};
    if (!platform_->create_zip_secure(src_stage_str.c_str(), dst_zip_str.c_str(),
                                      &file_count, &total_bytes, err_buf, sizeof(err_buf))) {
        if (out_err) *out_err = err_buf[0] ? std::string(err_buf) : "create_zip_secure failed";
        return false;
    }

    JsonValue report = JsonValue::object();
    report.obj_val["ok"] = JsonValue::boolean(true);
    report.obj_val["partner_id"] = JsonValue::string(export_rec.id);
    report.obj_val["native_id"] = JsonValue::integer(export_rec.native_id);
    report.obj_val["zip_path"] = JsonValue::string(dst_zip_str);
    report.obj_val["file_count"] = JsonValue::integer(static_cast<int64_t>(file_count));
    report.obj_val["total_bytes"] = JsonValue::integer(static_cast<int64_t>(total_bytes));
    report.obj_val["required_skill_mods"] = std::move(req_skills);
    out_report_json = json_serialize(report);
    return true;
}

bool PartnerArchiveManager::import_archive(std::string_view src_zip_path,
                                           std::string_view conflict_policy,
                                           std::string& out_report_json,
                                           std::string* out_err) {
    if (!store_ || !store_->is_open()) {
        if (out_err) *out_err = "partner store not open";
        return false;
    }
    if (!platform_ || !platform_->extract_zip_secure) {
        if (out_err) *out_err = "extract_zip_secure platform API unavailable";
        return false;
    }
    if (src_zip_path.empty()) {
        if (out_err) *out_err = "src_zip_path is required";
        return false;
    }
    const std::string policy = conflict_policy.empty() ? "reject" : std::string(conflict_policy);
    if (policy != "reject" && policy != "rename" && policy != "overwrite") {
        if (out_err) *out_err = "invalid conflict_policy (expected 'reject', 'rename', or 'overwrite')";
        return false;
    }

    ScopedTempDir staging{};
    staging.path = store_->root_dir() / "_staging" /
                   ("import_" + std::to_string(staging_seq_++));
    std::error_code ec;
    std::filesystem::remove_all(staging.path, ec);
    ec.clear();
    std::filesystem::create_directories(staging.path, ec);
    if (ec) {
        if (out_err) *out_err = "failed to create import staging directory: " + ec.message();
        return false;
    }

    uint32_t file_count = 0;
    uint64_t total_bytes = 0;
    char err_buf[256]{};
    const std::string src_zip_str(src_zip_path);
    const std::string stage_str = staging.path.string();
    if (!platform_->extract_zip_secure(src_zip_str.c_str(), stage_str.c_str(),
                                       &file_count, &total_bytes, err_buf, sizeof(err_buf))) {
        if (out_err) *out_err = err_buf[0] ? std::string(err_buf) : "extract_zip_secure failed";
        return false;
    }

    // Defense-in-depth scan: zero symlinks, zero forbidden extensions, zero executable binary magic.
    for (const auto& entry : std::filesystem::recursive_directory_iterator(staging.path, ec)) {
        if (ec) {
            if (out_err) *out_err = "failed scanning extracted archive: " + ec.message();
            return false;
        }
        if (entry.is_symlink()) {
            if (out_err) *out_err = "symlinks are forbidden in .arkpartner.zip archives";
            return false;
        }
        if (!entry.is_regular_file()) continue;
        const auto rel = std::filesystem::relative(entry.path(), staging.path, ec);
        if (ec) {
            if (out_err) *out_err = "failed resolving relative entry path";
            return false;
        }
        const std::string rel_str = to_slash_path(rel);
        if (!PartnerStore::is_safe_relative_asset_path(rel_str)) {
            if (out_err) *out_err = "unsafe path in archive: " + rel_str;
            return false;
        }
        if (PartnerStore::is_forbidden_executable_ext(rel_str)) {
            if (out_err) *out_err = "executable or script file rejected in .arkpartner.zip: " + rel_str;
            return false;
        }
        if (has_forbidden_binary_magic(entry.path())) {
            if (out_err) *out_err = "executable binary payload rejected in .arkpartner.zip: " + rel_str;
            return false;
        }
    }

    // Read and validate partner.json
    std::string partner_raw;
    if (!PartnerStore::read_text_file(staging.path / "partner.json", partner_raw)) {
        if (out_err) *out_err = "archive is missing partner.json";
        return false;
    }
    JsonValue pj;
    std::string perr;
    if (!json_parse(partner_raw, pj, &perr)) {
        if (out_err) *out_err = "invalid partner.json in archive: " + perr;
        return false;
    }
    StoredPartnerRecord rec{};
    if (!PartnerStore::record_from_json(pj, rec, false, out_err)) {
        return false;
    }
    if (!validate_record_asset_paths(rec, staging.path, out_err)) {
        return false;
    }

    // Optional manifest_meta.json SHA-256 verification + extra skill mod dependency declarations.
    std::vector<std::pair<std::string, std::string>> required_skills;
    std::unordered_set<std::string> seen_skills;
    for (const auto& sb : rec.skill_bindings) {
        const std::string key = sb.mod_id + ":" + sb.skill_id;
        if (seen_skills.insert(key).second) {
            required_skills.emplace_back(sb.mod_id, sb.skill_id);
        }
    }
    std::string meta_raw;
    if (PartnerStore::read_text_file(staging.path / "manifest_meta.json", meta_raw)) {
        JsonValue mj;
        if (!json_parse(meta_raw, mj, &perr) || !mj.is_object()) {
            if (out_err) *out_err = "invalid manifest_meta.json: " + perr;
            return false;
        }
        if (const auto* files = mj.find("files"); files && files->is_array() && platform_->sha256_file) {
            for (const auto& f : files->arr_val) {
                if (!f.is_object()) continue;
                const auto* pv = f.find("path");
                const auto* hv = f.find("sha256");
                if (!pv || !pv->is_string() || !hv || !hv->is_string() || hv->str_val.empty()) continue;
                if (!PartnerStore::is_safe_relative_asset_path(pv->str_val)) {
                    if (out_err) *out_err = "unsafe manifest_meta.json path: " + pv->str_val;
                    return false;
                }
                const auto fp = staging.path / std::filesystem::path(pv->str_val);
                if (!std::filesystem::is_regular_file(fp, ec)) {
                    if (out_err) *out_err = "missing file listed in manifest_meta.json: " + pv->str_val;
                    return false;
                }
                char hex[65]{};
                char herr[128]{};
                const std::string fps = fp.string();
                if (!platform_->sha256_file(fps.c_str(), hex, herr, sizeof(herr)) ||
                    hv->str_val != hex) {
                    if (out_err) *out_err = "SHA-256 checksum mismatch for " + pv->str_val;
                    return false;
                }
            }
        }
        if (const auto* rmods = mj.find("required_skill_mods"); rmods && rmods->is_array()) {
            for (const auto& rm : rmods->arr_val) {
                if (!rm.is_object()) continue;
                const std::string mid = rm.find("mod_id") ? rm.find("mod_id")->as_string() : "";
                const std::string sid = rm.find("skill_id") ? rm.find("skill_id")->as_string() : "";
                if (mid.empty() && sid.empty()) continue;
                const std::string key = mid + ":" + sid;
                if (seen_skills.insert(key).second) required_skills.emplace_back(mid, sid);
            }
        }
    }

    // Resolve ID conflict policy cleanly.
    std::string conflict_resolved = "none";
    const bool exists = !rec.id.empty() && store_->get(rec.id).has_value();
    if (exists) {
        if (policy == "reject") {
            if (out_err) *out_err = "partner already exists: " + rec.id;
            return false;
        } else if (policy == "rename") {
            rec.id.clear();
            rec.native_id = 0;
            conflict_resolved = "renamed";
        } else {
            conflict_resolved = "overwritten";
        }
    } else {
        // Never allow untrusted archives to hijack an existing native_id.
        rec.native_id = 0;
    }

    StoredPartnerRecord committed{};
    if (conflict_resolved == "overwritten") {
        // Atomic overwrite: stage all new assets first, back up old asset subdirs,
        // swap new assets in, then commit record; roll back completely on any failure.
        const auto dst_dir = store_->partner_dir(rec.id);
        if (dst_dir.empty()) {
            if (out_err) *out_err = "invalid destination partner directory";
            return false;
        }
        const std::string tag = std::to_string(staging_seq_++);
        const auto stage_dir = dst_dir / (".import_stage_" + tag);
        const auto backup_dir = dst_dir / (".import_bak_" + tag);
        std::filesystem::remove_all(stage_dir, ec);
        ec.clear();
        std::filesystem::remove_all(backup_dir, ec);
        ec.clear();

        auto cleanup_temps = [&]() {
            std::error_code cec;
            std::filesystem::remove_all(stage_dir, cec);
            cec.clear();
            std::filesystem::remove_all(backup_dir, cec);
        };

        std::filesystem::create_directories(stage_dir, ec);
        if (ec) {
            cleanup_temps();
            if (out_err) *out_err = "failed to create overwrite staging dir: " + ec.message();
            return false;
        }

        // 1. Copy all imported non-manifest files into stage_dir first.
        std::unordered_set<std::string> staged_top_entries;
        for (const auto& entry : std::filesystem::recursive_directory_iterator(staging.path, ec)) {
            if (ec) break;
            if (!entry.is_regular_file()) continue;
            const auto rel = std::filesystem::relative(entry.path(), staging.path, ec);
            if (ec) break;
            const std::string rel_str = to_slash_path(rel);
            if (rel_str == "partner.json" || rel_str == "manifest_meta.json") continue;
            if (auto it = rel.begin(); it != rel.end()) {
                staged_top_entries.insert(it->string());
            }
            const auto dst = stage_dir / rel;
            std::filesystem::create_directories(dst.parent_path(), ec);
            if (ec) break;
            std::filesystem::copy_file(entry.path(), dst, std::filesystem::copy_options::overwrite_existing, ec);
            if (ec) break;
        }
        if (ec) {
            cleanup_temps();
            if (out_err) *out_err = "failed to stage imported assets: " + ec.message();
            return false;
        }

        // 2. Move existing asset subdirs/entries to backup_dir.
        std::unordered_set<std::string> to_swap = {"assets", "spine", "spine_uncap", "voices"};
        for (const auto& name : staged_top_entries) to_swap.insert(name);
        std::vector<std::string> backed_up;
        std::filesystem::create_directories(backup_dir, ec);
        for (const auto& name : to_swap) {
            if (ec) break;
            const auto existing_path = dst_dir / name;
            std::error_code ex_ec;
            if (std::filesystem::exists(existing_path, ex_ec)) {
                std::filesystem::rename(existing_path, backup_dir / name, ec);
                if (!ec) backed_up.push_back(name);
            }
        }
        auto rollback_swap = [&]() {
            std::error_code rec_ec;
            for (const auto& name : staged_top_entries) {
                std::filesystem::remove_all(dst_dir / name, rec_ec);
                rec_ec.clear();
            }
            for (const auto& name : backed_up) {
                std::filesystem::rename(backup_dir / name, dst_dir / name, rec_ec);
                rec_ec.clear();
            }
            cleanup_temps();
        };
        if (ec) {
            rollback_swap();
            if (out_err) *out_err = "failed backing up existing partner assets: " + ec.message();
            return false;
        }

        // 3. Move staged asset entries into dst_dir.
        for (const auto& name : staged_top_entries) {
            std::filesystem::rename(stage_dir / name, dst_dir / name, ec);
            if (ec) break;
        }
        if (ec) {
            rollback_swap();
            if (out_err) *out_err = "failed committing staged partner assets: " + ec.message();
            return false;
        }

        // 4. Commit updated partner record; rollback assets if store commit fails.
        if (!store_->upsert_record(rec, &committed, out_err)) {
            rollback_swap();
            return false;
        }
        cleanup_temps();
    } else {
        if (!store_->upsert_record(rec, &committed, out_err)) {
            return false;
        }
        const auto dst_dir = store_->partner_dir(committed.id);
        for (const auto& entry : std::filesystem::recursive_directory_iterator(staging.path, ec)) {
            if (ec) break;
            if (!entry.is_regular_file()) continue;
            const auto rel = std::filesystem::relative(entry.path(), staging.path, ec);
            if (ec) break;
            const std::string rel_str = to_slash_path(rel);
            if (rel_str == "partner.json" || rel_str == "manifest_meta.json") continue;
            const auto dst = dst_dir / rel;
            std::filesystem::create_directories(dst.parent_path(), ec);
            if (ec) break;
            std::filesystem::copy_file(entry.path(), dst, std::filesystem::copy_options::overwrite_existing, ec);
            if (ec) break;
        }
        if (ec) {
            std::string del_err;
            (void)store_->delete_partner(committed.id, &del_err);
            if (out_err) *out_err = "failed to copy imported assets: " + ec.message();
            return false;
        }
    }

    // Query read-only Manager consent status for all referenced external skill mods.
    JsonValue skill_statuses = JsonValue::array();
    for (const auto& [mid, sid] : required_skills) {
        JsonValue st = build_mod_consent_json(services_, mid);
        st.obj_val["skill_id"] = JsonValue::string(sid);
        skill_statuses.arr_val.push_back(std::move(st));
    }

    JsonValue report = JsonValue::object();
    report.obj_val["ok"] = JsonValue::boolean(true);
    report.obj_val["partner_id"] = JsonValue::string(committed.id);
    report.obj_val["native_id"] = JsonValue::integer(committed.native_id);
    report.obj_val["conflict_resolved"] = JsonValue::string(conflict_resolved);
    report.obj_val["file_count"] = JsonValue::integer(static_cast<int64_t>(file_count));
    report.obj_val["total_bytes"] = JsonValue::integer(static_cast<int64_t>(total_bytes));
    report.obj_val["skill_mod_statuses"] = std::move(skill_statuses);
    out_report_json = json_serialize(report);
    return true;
}

} // namespace ark_partners_ext
