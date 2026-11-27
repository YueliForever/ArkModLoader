#include "mod_discovery/hot_reload_manager.hpp"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <sstream>
#include <unordered_set>

#include "ark/core/crash_breadcrumb.hpp"
#include "data/amod_package.hpp"
#include "data/atomic_document_store.hpp"
#include "data/zip_archive.hpp"
#include "host/native_extension_lifecycle.hpp"
#include "host/registry_port.hpp"

namespace ark::runtime {

namespace fs = std::filesystem;

namespace {

uint64_t next_archive_stage_seq() noexcept {
    static std::atomic<uint64_t> seq{1};
    return seq.fetch_add(1, std::memory_order_relaxed);
}

bool has_zip_extension(const fs::path& p) {
    std::string ext = p.extension().string();
    std::transform(ext.begin(), ext.end(), ext.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return ext == ".zip";
}

bool has_archive_extension(const fs::path& p) {
    return has_zip_extension(p) || data::AmodPackageVerifier::has_amod_extension(p);
}

data::AmodTrustStore build_trust_store(const std::vector<AmodTrustedPublisher>& pubs) {
    data::AmodTrustStore store;
    for (const auto& p : pubs) {
        store.add_key(data::AmodTrustedKey{
            p.key_id, p.publisher, p.public_key_hex, p.allow_native_code, p.allow_binding_profiles});
    }
    return store;
}

std::string sanitize_group_folder_name(std::string_view raw) {
    std::string out;
    out.reserve(std::min<size_t>(raw.size(), 96u));
    for (unsigned char c : raw) {
        if (out.size() >= 96u) break;
        if (c < 0x20u || c == '/' || c == '\\' || c == ':' || c == '*' ||
            c == '?' || c == '"' || c == '<' || c == '>' || c == '|') {
            if (!out.empty() && out.back() != '_') out.push_back('_');
        } else if (c == ' ') {
            if (!out.empty() && out.back() != '_') out.push_back('_');
        } else {
            out.push_back(static_cast<char>(c));
        }
    }
    // Strip any ".." path traversal tokens
    size_t pos = 0;
    while ((pos = out.find("..")) != std::string::npos) {
        out.replace(pos, 2, "_");
    }
    while (!out.empty() && (out.front() == '.' || out.front() == '_')) out.erase(out.begin());
    while (!out.empty() && (out.back() == '.' || out.back() == '_')) out.pop_back();
    if (out.empty()) out = "imported_mods";
    return out;
}

bool is_strictly_inside_root(const fs::path& target_canon, const fs::path& root_canon) {
    const std::string root_str = root_canon.generic_string();
    const std::string target_str = target_canon.generic_string();
    return !root_str.empty() &&
           target_str.size() > root_str.size() + 1 &&
           target_str.compare(0, root_str.size(), root_str) == 0 &&
           target_str[root_str.size()] == '/';
}

void prune_empty_ancestors(fs::path dir, const fs::path& root_canon) {
    std::error_code ec;
    while (!dir.empty()) {
        const fs::path canon = fs::weakly_canonical(dir, ec);
        if (ec || !is_strictly_inside_root(canon, root_canon)) break;
        if (!fs::is_directory(canon, ec) || !fs::is_empty(canon, ec)) break;
        fs::remove(canon, ec);
        if (ec) break;
        dir = dir.parent_path();
    }
}

struct ScopedDirCleanup {
    fs::path dir;
    ~ScopedDirCleanup() {
        if (!dir.empty()) {
            std::error_code ec;
            fs::remove_all(dir, ec);
        }
    }
};

struct InstallBatchItem {
    std::string id;
    fs::path src_dir;
    fs::path dst_dir;
    fs::path prior_dir;
    fs::path staged_dir;
    fs::path backup_dst_dir;
    fs::path backup_prior_dir;
    bool moved_prior = false;
    bool moved_dst = false;
    bool installed_new = false;
};

bool save_install_tx_journal(const fs::path& journal_path,
                             std::string_view state,
                             const fs::path& created_group_dir,
                             const std::vector<InstallBatchItem>& items) {
    core::json::JsonArray entries;
    entries.reserve(items.size());
    for (const auto& item : items) {
        core::json::JsonObject obj;
        obj.emplace_back("mod_id", core::json::JsonVal{item.id});
        obj.emplace_back("dst_dir", core::json::JsonVal{item.dst_dir.generic_string()});
        obj.emplace_back("backup_dst_dir", core::json::JsonVal{item.backup_dst_dir.generic_string()});
        obj.emplace_back("prior_dir", core::json::JsonVal{item.prior_dir.generic_string()});
        obj.emplace_back("backup_prior_dir", core::json::JsonVal{item.backup_prior_dir.generic_string()});
        obj.emplace_back("staged_dir", core::json::JsonVal{item.staged_dir.generic_string()});
        entries.emplace_back(core::json::JsonVal{std::move(obj)});
    }
    core::json::JsonObject root;
    root.emplace_back("state", core::json::JsonVal{std::string(state)});
    root.emplace_back("created_group_dir", core::json::JsonVal{created_group_dir.generic_string()});
    root.emplace_back("entries", core::json::JsonVal{std::move(entries)});
    return data::save_versioned_document(
        journal_path, "mod_install_tx", /*schema_version=*/1, core::json::JsonVal{std::move(root)});
}

bool paths_refer_to_same_dir(const fs::path& a, const fs::path& b) {
    if (a.empty() || b.empty()) return false;
    std::error_code ec_a;
    std::error_code ec_b;
    const fs::path ca = fs::weakly_canonical(a, ec_a);
    const fs::path cb = fs::weakly_canonical(b, ec_b);
    if (!ec_a && !ec_b) return ca == cb;
    return a.lexically_normal() == b.lexically_normal();
}

} // namespace

HotReloadManager::HotReloadManager(HotReloadConfig config)
    : b_(std::move(config)), trusted_publishers_(b_.trusted_publishers) {
    {
        std::lock_guard lock(mutex_);
        load_toggle_overrides_locked();
    }
    recover_interrupted_installs();
}

void HotReloadManager::recover_interrupted_installs() {
    if (b_.mods_root_dir.empty()) return;
    std::error_code ec;
    const fs::path root(b_.mods_root_dir);
    if (!fs::is_directory(root, ec)) return;
    const fs::path root_canon = fs::weakly_canonical(root, ec);
    if (ec || root_canon.empty()) return;

    std::vector<fs::path> tx_dirs;
    for (const auto& entry : fs::directory_iterator(root, ec)) {
        std::error_code e_ec;
        if (entry.is_symlink(e_ec) || !entry.is_directory(e_ec)) continue;
        const std::string name = entry.path().filename().string();
        if (name.starts_with(".ark_tx_")) {
            tx_dirs.push_back(entry.path());
        }
    }
    std::sort(tx_dirs.begin(), tx_dirs.end());

    for (const auto& tx_dir : tx_dirs) {
        const fs::path journal_path = tx_dir / "tx_journal.dat";
        const auto doc = data::load_versioned_document(
            journal_path, "mod_install_tx", /*current_schema_version=*/1);
        if (!doc.ok() || !doc.payload.is_obj()) {
            // Crashed before swap phase began (staging only); safe to discard hidden tx dir.
            fs::remove_all(tx_dir, ec);
            continue;
        }
        const auto* state_val = doc.payload.find("state");
        const std::string state = (state_val && state_val->is_str()) ? state_val->as_str() : "";
        if (state == "committed") {
            fs::remove_all(tx_dir, ec);
            continue;
        }
        if (state != "swapping") {
            fs::remove_all(tx_dir, ec);
            continue;
        }

        bool all_restored = true;
        if (const auto* arr = doc.payload.find("entries"); arr && arr->is_arr()) {
            const auto& vec = *arr->as_arr();
            for (auto it = vec.rbegin(); it != vec.rend(); ++it) {
                if (!it->is_obj()) continue;
                auto read_str = [&](const char* k) -> std::string {
                    const auto* v = it->find(k);
                    return (v && v->is_str()) ? v->as_str() : "";
                };
                const fs::path dst_dir(read_str("dst_dir"));
                const fs::path bak_dst(read_str("backup_dst_dir"));
                const fs::path prior_dir(read_str("prior_dir"));
                const fs::path bak_prior(read_str("backup_prior_dir"));
                const fs::path staged_dir(read_str("staged_dir"));

                std::error_code r_ec;
                const fs::path dst_canon = dst_dir.empty() ? fs::path{} : fs::weakly_canonical(dst_dir, r_ec);
                const bool dst_safe = !r_ec && is_strictly_inside_root(dst_canon, root_canon);
                if (!bak_dst.empty() && fs::exists(bak_dst, r_ec) && dst_safe) {
                    if (fs::exists(dst_dir, r_ec)) {
                        fs::remove_all(dst_dir, r_ec);
                    }
                    fs::create_directories(dst_dir.parent_path(), r_ec);
                    fs::rename(bak_dst, dst_dir, r_ec);
                    if (r_ec) all_restored = false;
                } else if (dst_safe && !staged_dir.empty() && !fs::exists(staged_dir, r_ec) &&
                           fs::exists(dst_dir, r_ec)) {
                    // Brand-new member of a multi-mod batch moved into dst_dir before abort: roll back.
                    fs::remove_all(dst_dir, r_ec);
                    if (r_ec) all_restored = false;
                }

                r_ec.clear();
                const fs::path prior_canon = prior_dir.empty() ? fs::path{} : fs::weakly_canonical(prior_dir, r_ec);
                const bool prior_safe = !r_ec && is_strictly_inside_root(prior_canon, root_canon);
                if (!bak_prior.empty() && fs::exists(bak_prior, r_ec) && prior_safe) {
                    if (fs::exists(prior_dir, r_ec)) {
                        fs::remove_all(prior_dir, r_ec);
                    }
                    fs::create_directories(prior_dir.parent_path(), r_ec);
                    fs::rename(bak_prior, prior_dir, r_ec);
                    if (r_ec) all_restored = false;
                }
            }
        }

        if (const auto* grp = doc.payload.find("created_group_dir"); grp && grp->is_str() && !grp->as_str().empty()) {
            prune_empty_ancestors(fs::path(grp->as_str()), root_canon);
        }

        if (all_restored) {
            fs::remove_all(tx_dir, ec);
            if (b_.logger) {
                b_.logger->log(ARK_LOG_WARN, "HotReload",
                               "Recovered interrupted mod install transaction and restored prior files: " +
                                   tx_dir.filename().string());
            }
        }
    }
}

void HotReloadManager::add_trusted_publisher(AmodTrustedPublisher pub) {
    std::lock_guard lock(mutex_);
    for (auto& existing : trusted_publishers_) {
        if (existing.key_id == pub.key_id) {
            existing = std::move(pub);
            return;
        }
    }
    trusted_publishers_.push_back(std::move(pub));
}

AmodInspectSummary HotReloadManager::verify_amod_package(std::string_view amod_path,
                                                         bool require_trusted) const {
    AmodInspectSummary out;
    if (amod_path.empty()) {
        out.error = "Empty .amod package path";
        return out;
    }
    std::vector<AmodTrustedPublisher> pubs_copy;
    {
        std::lock_guard lock(mutex_);
        pubs_copy = trusted_publishers_;
    }
    const auto store = build_trust_store(pubs_copy);
    const fs::path stage_parent = !b_.import_dir.empty()
                                      ? fs::path(b_.import_dir)
                                      : (!b_.mods_root_dir.empty() ? fs::path(b_.mods_root_dir)
                                                                   : fs::temp_directory_path());
    std::error_code ec;
    fs::create_directories(stage_parent, ec);
    const fs::path stage_dir = stage_parent / (".ark_amod_verify_" + std::to_string(next_archive_stage_seq()));

    data::AmodVerifyOptions vopts;
    vopts.loader_api_version = b_.loader_api_version;
    vopts.require_trusted_signature = require_trusted || b_.require_trusted_amod_signatures;
    vopts.extract_payload = false;

    const auto vres = data::AmodPackageVerifier::verify_package(fs::path(amod_path), stage_dir, &store, vopts);
    out.ok = vres.ok;
    out.signature_valid = vres.signature_valid;
    out.signed_by_trusted_key = vres.signed_by_trusted_key;
    out.contains_native_binary = vres.contains_native_binary;
    out.loader_api_compatible = vres.loader_api_compatible;
    out.package_type = std::string(data::amod_package_type_name(vres.metadata.package_type));
    out.id = vres.metadata.id;
    out.name = vres.metadata.name;
    out.version = vres.metadata.version.to_string();
    out.loader_api = vres.metadata.loader_api;
    out.publisher = vres.publisher;
    out.key_id = vres.key_id;
    out.native_abi = vres.metadata.native_abi;
    out.package_sha256 = vres.package_sha256;
    if (vres.metadata.profile_target) {
        out.target_platform = vres.metadata.profile_target->platform;
        out.target_arch = vres.metadata.profile_target->arch;
        out.target_build_id = vres.metadata.profile_target->build_id;
        out.target_profile_id = vres.metadata.profile_target->profile_id;
        out.target_game_version = vres.metadata.profile_target->game_version;
    }
    out.permissions = vres.metadata.permissions;
    out.high_risk_permissions = vres.high_risk_permissions;
    out.error = vres.error;
    return out;
}

ProfileInstallSummary HotReloadManager::install_profile_package(std::string_view amod_path,
                                                                std::string_view expected_platform,
                                                                std::string_view expected_arch,
                                                                std::string_view expected_build_id) {
    ProfileInstallSummary out;
    if (amod_path.empty()) {
        out.error = "Empty .amod profile package path";
        return out;
    }
    const fs::path profiles_root = !b_.profiles_dir.empty()
                                       ? fs::path(b_.profiles_dir)
                                       : (!b_.mods_root_dir.empty()
                                              ? (fs::path(b_.mods_root_dir).parent_path() / "profiles")
                                              : fs::path{});
    if (profiles_root.empty()) {
        out.error = "profiles_dir is not configured";
        return out;
    }

    std::vector<AmodTrustedPublisher> pubs_copy;
    {
        std::lock_guard lock(mutex_);
        pubs_copy = trusted_publishers_;
    }
    const auto store = build_trust_store(pubs_copy);
    const fs::path stage_parent = !b_.import_dir.empty()
                                      ? fs::path(b_.import_dir)
                                      : profiles_root;
    std::error_code ec;
    fs::create_directories(stage_parent, ec);
    const fs::path stage_dir = stage_parent / (".ark_profile_stage_" + std::to_string(next_archive_stage_seq()));

    data::AmodProfileInstallOptions iopts;
    iopts.loader_api_version = b_.loader_api_version;
    iopts.expected_platform = std::string(expected_platform);
    iopts.expected_arch = std::string(expected_arch);
    iopts.expected_build_id = std::string(expected_build_id);

    const auto ires = data::AmodProfileInstaller::install_profile_package(
        fs::path(amod_path), profiles_root, stage_dir, &store, iopts);
    out.ok = ires.ok;
    out.requires_restart = ires.requires_restart;
    out.profile_id = ires.profile_id;
    out.platform = ires.platform;
    out.arch = ires.arch;
    out.build_id = ires.build_id;
    out.game_version = ires.game_version;
    out.installed_path = ires.installed_path;
    out.publisher = ires.publisher;
    out.key_id = ires.key_id;
    out.error = ires.error;
    if (out.ok && b_.logger) {
        b_.logger->log(ARK_LOG_INFO, "HotReload",
                       "Installed signed binding profile '" + out.profile_id + "' (" + out.platform + "/" +
                           out.arch + ", build_id=" + out.build_id + ") to " + out.installed_path +
                           " (restart required)");
    }
    return out;
}

void HotReloadManager::set_sandbox_changed_callback(SandboxChangedCallback cb) {
    std::lock_guard lock(mutex_);
    sandbox_cb_ = std::move(cb);
}

bool HotReloadManager::is_safe_mod_folder_name(std::string_view id) noexcept {
    if (id.empty() || id.size() > 96) return false;
    if (id == "." || id == ".." || id.find("..") != std::string_view::npos) return false;
    for (unsigned char c : id) {
        const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                        (c >= '0' && c <= '9') || c == '_' || c == '-' || c == '.';
        if (!ok) return false;
    }
    return true;
}

std::string HotReloadManager::derive_mod_dir(const core::ModManifest& m) {
    if (!m.entry_script.empty()) {
        return fs::path(m.entry_script).parent_path().generic_string();
    }
    if (!m.native_entry.empty()) {
        return fs::path(m.native_entry).parent_path().generic_string();
    }
    if (!m.asset_root.empty()) {
        fs::path p(m.asset_root);
        if (fs::exists(p / "mod.json")) return p.generic_string();
        return p.parent_path().generic_string();
    }
    return {};
}

void HotReloadManager::apply_sandbox_policy_locked(const core::ModManifest& m,
                                                   bool protected_mod,
                                                   ModRuntimeState& st) const {
    st.server_is_official = server_is_official_;
    if (protected_mod) {
        st.declared_type = "VIS";
        st.display_type = "VIS";
        st.sandbox_declared = false;
        st.sandbox_enforced = false;
        st.risk_warning = false;
        st.high_risk_edit = false;
        st.risk_reason.clear();
        return;
    }
    const auto edit_it = high_risk_edit_mods_.find(m.id);
    const bool has_runtime_edit = (edit_it != high_risk_edit_mods_.end());
    const std::string_view edit_reason = has_runtime_edit ? std::string_view(edit_it->second) : std::string_view{};
    const auto pol = m.evaluate_sandbox_policy(server_is_official_, has_runtime_edit, edit_reason);
    st.declared_type = std::string(core::ModManifest::mod_category_code(pol.declared_type));
    st.display_type = std::string(core::ModManifest::mod_category_code(pol.display_type));
    st.sandbox_declared = pol.sandbox_declared;
    st.sandbox_enforced = pol.sandbox_enforced;
    st.risk_warning = pol.risk_warning;
    st.high_risk_edit = pol.high_risk_edit;
    st.risk_reason = pol.risk_reason;
}

ArkSandboxMode HotReloadManager::recompute_all_sandbox_policies_locked() {
    ArkSandboxMode next = ARK_SANDBOX_STANDARD;
    for (auto& st : mods_) {
        if (st.protected_mod) {
            core::ModManifest dummy{};
            dummy.id = st.id;
            apply_sandbox_policy_locked(dummy, true, st);
            continue;
        }
        auto mit = known_manifests_.find(st.id);
        if (mit != known_manifests_.end()) {
            apply_sandbox_policy_locked(mit->second, false, st);
        } else if (auto nit = active_native_mods_.find(st.id); nit != active_native_mods_.end()) {
            apply_sandbox_policy_locked(nit->second, false, st);
        } else {
            core::ModManifest synth{};
            synth.id = st.id;
            synth.capabilities = st.capabilities;
            apply_sandbox_policy_locked(synth, false, st);
        }
        if (st.loaded && st.sandbox_enforced) {
            next = ARK_SANDBOX_OFFLINE;
        }
    }
    for (const auto& [nid, nm] : active_native_mods_) {
        const auto edit_it = high_risk_edit_mods_.find(nid);
        const bool has_edit = (edit_it != high_risk_edit_mods_.end());
        if (nm.requires_offline_sandbox(server_is_official_, has_edit)) {
            next = ARK_SANDBOX_OFFLINE;
            break;
        }
    }
    sandbox_mode_ = next;
    return next;
}

void HotReloadManager::evaluate_manifest_gate(const core::ModManifest& m,
                                              uint32_t granted_mask,
                                              bool protected_mod,
                                              ModRuntimeState& st) const {
    st.manifest_version = m.manifest_version;
    st.loader_api = m.loader_api;
    st.high_risk_capabilities = m.high_risk_capabilities();
    st.granted_capabilities = granted_mask & st.high_risk_capabilities;
    st.incompatible_api = false;
    st.awaiting_consent = false;
    st.pending_permissions.clear();

    if (m.loader_api_range && !m.loader_api_range->matches(b_.loader_api_version)) {
        st.incompatible_api = true;
        st.last_error = "Incompatible loader_api '" + m.loader_api +
                        "' (current " + b_.loader_api_version.to_string() + ")";
        return;
    }

    if (m.abi_min_packed.has_value()) {
        const uint32_t provided_abi = core::ModManifest::current_c_abi_version();
        if (!core::ModManifest::is_abi_compatible(*m.abi_min_packed, provided_abi)) {
            st.incompatible_api = true;
            st.last_error = "Incompatible abi_min '" + m.abi_min + "' (host ABI " +
                            std::to_string(ARK_API_VERSION_MAJOR_OF(provided_abi)) + "." +
                            std::to_string(ARK_API_VERSION_MINOR_OF(provided_abi)) + ")";
            return;
        }
    }

    if (!protected_mod && b_.enforce_permission_consent && m.requires_user_consent()) {
        const uint32_t pending = st.high_risk_capabilities & ~granted_mask;
        if (pending != ARK_CAP_NONE) {
            st.awaiting_consent = true;
            st.pending_permissions = core::ModManifest::capability_names(pending);
            std::string joined;
            for (size_t i = 0; i < st.pending_permissions.size(); ++i) {
                if (i > 0) joined += ", ";
                joined += st.pending_permissions[i];
            }
            st.last_error = "Awaiting user consent for permissions: " + joined;
        }
    }
}

void HotReloadManager::load_toggle_overrides_locked() {
    toggle_overrides_.clear();
    granted_consents_.clear();
    if (b_.state_file_path.empty()) return;

    const auto doc = data::load_versioned_document(
        fs::path(b_.state_file_path), "mods_state", /*current_schema_version=*/1);
    if (doc.ok() && doc.payload.is_obj()) {
        if (const auto* toggles = doc.payload.find("enabled"); toggles && toggles->is_obj()) {
            for (const auto& [id, v] : *toggles->as_obj()) {
                if (v.is_bool()) toggle_overrides_[id] = v.as_bool();
                else if (v.is_num()) toggle_overrides_[id] = (v.as_int() != 0);
            }
        }
        if (const auto* consents = doc.payload.find("consents"); consents && consents->is_obj()) {
            for (const auto& [id, v] : *consents->as_obj()) {
                if (v.is_num()) {
                    const uint32_t mask = static_cast<uint32_t>(std::max<int64_t>(0, v.as_int()));
                    if (mask != 0) granted_consents_[id] = mask;
                }
            }
        }
        return;
    }
    if (doc.status != data::DocumentLoadStatus::LegacyFormat) return;

    // Seamless fallback for pre- legacy `mods_state.dat` line format
    std::ifstream ifs(b_.state_file_path);
    if (!ifs.is_open()) return;
    std::string line;
    while (std::getline(ifs, line)) {
        while (!line.empty() && (line.back() == '\r' || line.back() == '\n')) line.pop_back();
        if (line.empty() || line[0] == '#') continue;
        const size_t eq = line.find('=');
        if (eq == std::string::npos || eq == 0) continue;
        const std::string key = line.substr(0, eq);
        const std::string val = line.substr(eq + 1);
        constexpr std::string_view kConsentPrefix = "consent:";
        if (key.size() > kConsentPrefix.size() &&
            std::string_view(key).starts_with(kConsentPrefix)) {
            const std::string mod_id = key.substr(kConsentPrefix.size());
            char* endp = nullptr;
            const unsigned long mask = std::strtoul(val.c_str(), &endp, 0);
            if (endp && endp != val.c_str()) {
                granted_consents_[mod_id] = static_cast<uint32_t>(mask);
            }
            continue;
        }
        toggle_overrides_[key] = (val == "1" || val == "true");
    }
}

void HotReloadManager::save_toggle_overrides_locked() const {
    if (b_.state_file_path.empty()) return;
    std::vector<std::pair<std::string, bool>> sorted_toggles(
        toggle_overrides_.begin(), toggle_overrides_.end());
    std::sort(sorted_toggles.begin(), sorted_toggles.end(),
              [](const auto& a, const auto& b) { return a.first < b.first; });
    core::json::JsonObject enabled_obj;
    enabled_obj.reserve(sorted_toggles.size());
    for (const auto& [id, en] : sorted_toggles) {
        enabled_obj.emplace_back(id, core::json::JsonVal{en});
    }

    std::vector<std::pair<std::string, uint32_t>> sorted_consents(
        granted_consents_.begin(), granted_consents_.end());
    std::sort(sorted_consents.begin(), sorted_consents.end(),
              [](const auto& a, const auto& b) { return a.first < b.first; });
    core::json::JsonObject consents_obj;
    for (const auto& [id, mask] : sorted_consents) {
        if (mask != 0) consents_obj.emplace_back(id, core::json::JsonVal{static_cast<double>(mask)});
    }

    core::json::JsonObject root;
    root.emplace_back("enabled", core::json::JsonVal{std::move(enabled_obj)});
    root.emplace_back("consents", core::json::JsonVal{std::move(consents_obj)});
    (void)data::save_versioned_document(
        fs::path(b_.state_file_path), "mods_state", /*schema_version=*/1,
        core::json::JsonVal{std::move(root)});
}

void HotReloadManager::teardown_mod_resources(std::string_view mod_id) {
    if (mod_id.empty()) return;
    {
        std::lock_guard lock(mutex_);
        high_risk_edit_mods_.erase(std::string(mod_id));
    }
    if (b_.script_engine)   b_.script_engine->remove_callbacks_for_mod(mod_id);
    if (b_.main_thread)     b_.main_thread->cancel_for_owner(mod_id);
    if (b_.module_registry) b_.module_registry->notify_mod_unload(mod_id);
    if (b_.on_mod_unload)   b_.on_mod_unload(mod_id);
    if (b_.vfs)             b_.vfs->unmount_mod(mod_id);
}

ReloadSummary HotReloadManager::load_initial_mods() {
    return reload_internal(true, true);
}

ReloadSummary HotReloadManager::reload_all_mods() {
    // Re-entrancy safe: keeps protected system mods (like ark.mod_manager) live!
    bool need_sys = false;
    {
        std::lock_guard lock(mutex_);
        need_sys = !system_mods_loaded_;
    }
    return reload_internal(need_sys);
}

ReloadSummary HotReloadManager::reload_internal(bool include_protected_system_mods, bool native_startup) {
    ReloadSummary summary{};
    std::vector<std::string> prev_user_mounted;
    std::vector<std::string> prev_sys_mounted;
    std::unordered_map<std::string, bool> overrides_copy;
    std::unordered_map<std::string, uint32_t> consents_copy;
    std::unordered_map<std::string, core::ModManifest> active_native;
    std::unordered_map<std::string, std::string> edit_mods_copy;
    bool server_is_official = true;
    SandboxChangedCallback sb_cb;

    {
        std::lock_guard lock(mutex_);
        prev_user_mounted = mounted_user_mod_ids_;
        mounted_user_mod_ids_.clear();
        if (include_protected_system_mods) {
            prev_sys_mounted = mounted_system_mod_ids_;
            mounted_system_mod_ids_.clear();
        }
        overrides_copy = toggle_overrides_;
        consents_copy = granted_consents_;
        active_native = active_native_mods_;
        edit_mods_copy = high_risk_edit_mods_;
        server_is_official = server_is_official_;
        if (native_startup) {
            native_startup = !native_startup_attempted_ && b_.load_native_mod;
            native_startup_attempted_ = true;
        }
        sb_cb = sandbox_cb_;
    }

    // 1. Clean teardown of previous user mods (and system mods only on cold initial load)
    for (const auto& mid : prev_user_mounted) {
        teardown_mod_resources(mid);
    }
    if (include_protected_system_mods) {
        for (const auto& sid : prev_sys_mounted) {
            teardown_mod_resources(sid);
        }
        if (b_.script_engine) {
            b_.script_engine->reset_vm();
        }
    }
    if (b_.script_engine) {
        b_.script_engine->collect_garbage();
    }
    if (b_.purge_vfs_cache) {
        b_.purge_vfs_cache();
    }

    // 2. Recover any interrupted transactional installs, then scan mods_root_dir (+ optional legacy system_mods_root_dir).
    recover_interrupted_installs();
    //    Behavior for built-in Mod Manager UI (`ark.mod_manager`):
    //      (1) If NO mod with id == "ark.mod_manager" is found, generate the default copy
    //          inside `mods_root_dir/ark.mod_manager/` and re-scan normally.
    //      (2) If one ALREADY exists in `mods_root_dir`, load it directly WITHOUT any
    //          hash/content verification or overwrite so third-party customizers can freely edit it!
    std::vector<std::string> warnings;
    auto scanned_extra_sys = b_.system_mods_root_dir.empty()
                                 ? std::vector<core::ModManifest>{}
                                 : ModScanner::scan_directory(b_.system_mods_root_dir, &warnings);
    auto scanned_mods_dir = b_.mods_root_dir.empty()
                                ? std::vector<core::ModManifest>{}
                                : ModScanner::scan_directory(b_.mods_root_dir, &warnings);

    auto has_manager_mod = [&](const std::vector<core::ModManifest>& list) {
        return std::any_of(list.begin(), list.end(), [](const core::ModManifest& m) {
            return m.id == kBuiltinModManagerId;
        });
    };

    if (!b_.mods_root_dir.empty() && b_.provision_builtin_manager &&
        !has_manager_mod(scanned_mods_dir) && !has_manager_mod(scanned_extra_sys)) {
        if (b_.logger) {
            b_.logger->log(ARK_LOG_INFO, "HotReload",
                           "No Mod Manager UI found in mods/; generating default ark.mod_manager...");
        }
        if (b_.provision_builtin_manager(b_.mods_root_dir)) {
            warnings.clear();
            scanned_mods_dir = ModScanner::scan_directory(b_.mods_root_dir, &warnings);
        }
    } else if (b_.repair_builtin_manager_fonts) {
        auto repair_fonts_if_missing = [&](const std::vector<core::ModManifest>& list) {
            namespace fs = std::filesystem;
            for (const auto& m : list) {
                if (m.id != kBuiltinModManagerId) continue;
                const std::string mod_dir = derive_mod_dir(m);
                if (mod_dir.empty()) continue;
                std::error_code ec;
                const fs::path fonts_dir = fs::path(mod_dir) / "assets" / "Fonts";
                const bool has_semi = fs::is_regular_file(fonts_dir / "L2-Semibold.ttf", ec);
                ec.clear();
                const bool has_reg = fs::is_regular_file(fonts_dir / "L2-Regular.ttf", ec);
                if (!has_semi || !has_reg) {
                    if (b_.logger) {
                        b_.logger->log(ARK_LOG_INFO, "HotReload",
                                       "Existing ark.mod_manager is missing bundled CJK fonts; backfilling assets/Fonts/ without overwriting user scripts");
                    }
                    b_.repair_builtin_manager_fonts(mod_dir);
                }
            }
        };
        repair_fonts_if_missing(scanned_mods_dir);
        repair_fonts_if_missing(scanned_extra_sys);
    }

    if (b_.logger) {
        for (const auto& w : warnings) {
            b_.logger->log(ARK_LOG_WARN, "HotReload", w);
        }
    }

    // Partition into protected manager mod(s) vs regular user mods.
    // Any mod with id == "ark.mod_manager" (whether default or third-party customized in mods/)
    // is kept protected (cannot be disabled/deleted via UI, stays alive across Safe Mode & reloads).
    std::vector<core::ModManifest> scanned_sys;
    std::vector<core::ModManifest> scanned_user;
    for (auto& m : scanned_mods_dir) {
        if (m.id == kBuiltinModManagerId) {
            scanned_sys.push_back(std::move(m));
        } else {
            scanned_user.push_back(std::move(m));
        }
    }
    for (auto& m : scanned_extra_sys) {
        const bool already_present = std::any_of(
            scanned_sys.begin(), scanned_sys.end(),
            [&](const core::ModManifest& x) { return x.id == m.id; });
        if (!already_present) {
            scanned_sys.push_back(std::move(m));
        }
    }

    const bool safe_mode = b_.crash_guard && b_.crash_guard->in_safe_mode();
    summary.safe_mode = safe_mode;
    summary.safe_mode_exit_scheduled = b_.crash_guard && b_.crash_guard->safe_mode_exit_scheduled();

    std::vector<ModRuntimeState> next_states;
    std::vector<std::string> newly_sys_mounted;
    std::vector<std::string> newly_user_mounted;

    // 3. Process protected built-in system mods (ALWAYS enabled & active, even in Safe Mode!)
    for (const auto& m : scanned_sys) {
        ModRuntimeState st;
        st.id = m.id;
        st.name = m.name.empty() ? m.id : m.name;
        st.version = std::to_string(m.version.major) + "." +
                     std::to_string(m.version.minor) + "." +
                     std::to_string(m.version.patch);
        st.priority = m.priority;
        st.enabled = true;
        st.protected_mod = true;
        st.mod_dir = derive_mod_dir(m);
        st.asset_root = m.asset_root;
        st.entry_script = m.entry_script;
        st.capabilities = m.capabilities;
        evaluate_manifest_gate(m, 0xFFFFFFFFu, true, st);

        if (include_protected_system_mods) {
            bool ok = true;
            std::string err;
            if (b_.vfs && !m.asset_root.empty()) {
                b_.vfs->mount_directory(m.id, m.priority, "", m.asset_root);
            }
            if (b_.script_engine && !m.entry_script.empty()) {
                b_.script_engine->set_mod_capabilities(m.id, m.capabilities);
                b_.script_engine->set_mod_capability_ids(m.id, m.effective_capability_ids());
                b_.script_engine->set_mod_experimental_apis(m.id, m.allows_experimental_apis());
                ok = b_.script_engine->execute_file(m.id, m.priority, m.entry_script, &err);
            }
            st.loaded = ok;
            if (!ok) {
                st.last_error = err;
                if (b_.logger) {
                    b_.logger->log(ARK_LOG_ERROR, "HotReload",
                                   "Built-in system mod failed (" + m.id + "): " + err);
                }
            } else {
                newly_sys_mounted.push_back(m.id);
                ++summary.loaded;
            }
        } else {
            // Already running in the live VM
            st.loaded = true;
            ++summary.loaded;
        }
        next_states.push_back(std::move(st));
    }
    if (include_protected_system_mods) {
        std::lock_guard lock(mutex_);
        system_mods_loaded_ = true;
    }

    // 4. Process user mods (deduplicated against protected system mod IDs)
    for (const auto& [id, running] : active_native) {
        const auto found = std::find_if(scanned_user.begin(), scanned_user.end(),
                                        [&](const core::ModManifest& mod) { return mod.id == id; });
        if (found == scanned_user.end()) {
            scanned_user.push_back(running);
        } else {
            *found = running;
        }
    }
    std::vector<core::ModManifest> user_candidates;
    std::unordered_set<std::string> native_candidates;
    std::unordered_map<std::string, core::ModManifest> scanned_manifest_map;
    for (const auto& m : scanned_user) {
        const bool collides_existing = std::any_of(
            next_states.begin(), next_states.end(),
            [&](const ModRuntimeState& s) { return s.id == m.id; });
        if (collides_existing) continue;
        scanned_manifest_map.insert_or_assign(m.id, m);

        ModRuntimeState st;
        st.id = m.id;
        st.name = m.name.empty() ? m.id : m.name;
        st.version = std::to_string(m.version.major) + "." +
                     std::to_string(m.version.minor) + "." +
                     std::to_string(m.version.patch);
        st.priority = m.priority;
        st.protected_mod = false;
        st.mod_dir = derive_mod_dir(m);
        st.asset_root = m.asset_root;
        st.entry_script = m.entry_script;
        st.native_entry = m.effective_native_entry();
        st.capabilities = m.capabilities;
        st.is_native_binary = m.is_native_entry();

        const uint32_t granted_mask =
            consents_copy.contains(m.id) ? consents_copy.at(m.id) : ARK_CAP_NONE;
        evaluate_manifest_gate(m, granted_mask, false, st);

        auto ov_it = overrides_copy.find(m.id);
        st.enabled = (ov_it != overrides_copy.end()) ? ov_it->second : true;

        if (b_.crash_guard) {
            if (auto q = b_.crash_guard->quarantine_info(m.id)) {
                st.quarantined = true;
                st.last_error = q->reason;
                ++summary.quarantined;
            }
        }

        if (active_native.contains(m.id)) {
            st.native_active = true;
            st.requires_restart = !st.enabled || st.quarantined || st.awaiting_consent || st.incompatible_api;
            if (!m.has_lua_entry() || !st.quarantined) {
                st.loaded = true;
                ++summary.loaded;
            }
        } else if (st.is_native_binary) {
            st.requires_restart = st.enabled && !st.quarantined && !st.incompatible_api &&
                                  !st.awaiting_consent && !native_startup;
            if (!b_.load_native_mod && st.last_error.empty()) {
                st.last_error = "Native plugins are unavailable on this host";
            }
        }

        const bool gate_blocked = st.incompatible_api || st.awaiting_consent;
        const bool will_start = st.enabled && !st.quarantined && !gate_blocked &&
                                (!st.is_native_binary || native_startup);
        if (!safe_mode && (st.loaded || will_start)) {
            user_candidates.push_back(m);
            if (st.is_native_binary) native_candidates.insert(m.id);
        }
        next_states.push_back(std::move(st));
    }

    summary.discovered = next_states.size();

    // 5. Resolve user mod dependency order & enforce sandbox mode
    const bool native_needs_offline = std::any_of(active_native.begin(), active_native.end(),
        [&](const auto& mod) {
            return mod.second.requires_offline_sandbox(server_is_official, edit_mods_copy.contains(mod.first));
        });
    ArkSandboxMode eff_sandbox = native_needs_offline ? ARK_SANDBOX_OFFLINE : ARK_SANDBOX_STANDARD;

    bool cap_graph_dirty = false;
    if (!safe_mode && !user_candidates.empty()) {
        std::vector<core::ProvidedDependency> provided_deps;
        std::unordered_set<std::string> provided_ids;
        if (b_.query_host_dependencies) {
            for (auto& hd : b_.query_host_dependencies()) {
                if (!hd.id.empty() && provided_ids.insert(hd.id).second) {
                    provided_deps.push_back(std::move(hd));
                }
            }
        } else if (b_.module_registry) {
            for (const auto& node : b_.module_registry->capability_graph().modules) {
                if (node.module_id.empty() || !provided_ids.insert(node.module_id).second) continue;
                core::ProvidedDependency dep{};
                dep.id = node.module_id;
                dep.version = b_.loader_api_version;
                dep.active = node.is_active();
                dep.unavailable_reason = node.reason.empty() && !dep.active
                    ? std::string(module_activation_state_name(node.state))
                    : node.reason;
                provided_deps.push_back(std::move(dep));
            }
        }
        std::unordered_set<std::string> candidate_ids;
        candidate_ids.reserve(user_candidates.size());
        for (const auto& cm : user_candidates) candidate_ids.insert(cm.id);
        for (const auto& st : next_states) {
            if (st.protected_mod || candidate_ids.contains(st.id) || !provided_ids.insert(st.id).second) {
                continue;
            }
            core::ProvidedDependency dep{};
            dep.id = st.id;
            dep.version = core::SemVer::parse(st.version).value_or(core::SemVer{0, 0, 0});
            dep.active = false;
            if (!st.enabled) {
                dep.unavailable_reason = "Disabled";
            } else if (st.quarantined) {
                dep.unavailable_reason = st.last_error.empty() ? "Quarantined" : ("Quarantined: " + st.last_error);
            } else if (!st.last_error.empty()) {
                dep.unavailable_reason = st.last_error;
            } else if (st.requires_restart) {
                dep.unavailable_reason = "Requires restart";
            } else {
                dep.unavailable_reason = "Not active";
            }
            provided_deps.push_back(std::move(dep));
        }

        auto plan = core::ModResolver::resolve_partial(
            user_candidates, provided_deps,
            b_.loader_api_version, core::ModManifest::current_c_abi_version(), server_is_official);

        for (const auto& rej : plan.rejected_mods) {
            if (b_.logger) {
                b_.logger->log(ARK_LOG_WARN, "HotReload",
                               "Mod '" + rej.id + "' skipped: " + rej.reason);
            }
            for (auto& st : next_states) {
                if (st.id == rej.id) {
                    if (!st.native_active) {
                        st.loaded = false;
                    }
                    st.last_error = rej.reason;
                    break;
                }
            }
        }

        if (plan.offline_sandbox_required) eff_sandbox = ARK_SANDBOX_OFFLINE;
        for (const auto& mod : plan.ordered_mods) {
            if (mod.requires_offline_sandbox(server_is_official, edit_mods_copy.contains(mod.id))) {
                eff_sandbox = ARK_SANDBOX_OFFLINE;
                break;
            }
        }
        if (b_.script_engine) b_.script_engine->set_sandbox_mode(eff_sandbox);
        if (sb_cb) sb_cb(eff_sandbox);

        const uint32_t provided_abi = core::ModManifest::current_c_abi_version();
        std::unordered_map<std::string, std::string> failed_in_pass;

        for (const auto& mod : plan.ordered_mods) {
            const bool native_already_active = active_native.contains(mod.id);
            if (native_already_active && !mod.has_lua_entry()) continue;

            if (b_.crash_guard) b_.crash_guard->set_active_loading_mod(mod.id);
            const bool native_mod = native_candidates.contains(mod.id) && !native_already_active;
            const bool lua_part = mod.has_lua_entry();
            core::CrashBreadcrumb::Scope load_bc(mod.id, native_mod ? "boot.load_native" : "boot.load_lua");

            std::string failed_dep_id;
            std::string failed_dep_reason;
            for (const auto& dep : mod.dependencies) {
                if (const auto fit = failed_in_pass.find(dep.id); fit != failed_in_pass.end()) {
                    failed_dep_id = dep.id;
                    failed_dep_reason = fit->second;
                    break;
                }
            }
            bool mod_ok = failed_dep_id.empty();
            const bool dependency_failed = !failed_dep_id.empty();
            bool degraded_missing_bindings = false;
            std::string mod_err;
            NativeExtensionPreflightResult native_pre{};
            const bool track_native_cap =
                native_mod && b_.module_registry &&
                (mod.manifest_version >= 3 || !mod.provided_capabilities.empty() ||
                 !mod.required_binding_keys.empty());

            if (mod_ok && native_mod) {
                std::unordered_set<std::string> active_ext_ids;
                active_ext_ids.reserve(active_native.size() + newly_user_mounted.size() + provided_deps.size());
                for (const auto& [nid, _] : active_native) active_ext_ids.insert(nid);
                for (const auto& uid : newly_user_mounted) active_ext_ids.insert(uid);
                for (const auto& pd : provided_deps) {
                    if (pd.active) active_ext_ids.insert(pd.id);
                }

                native_pre = evaluate_native_extension_preflight(
                    mod, provided_abi, b_.loader_api_version, b_.module_registry, active_ext_ids);
                if (!native_pre.ok) {
                    mod_ok = false;
                    mod_err = native_pre.error;
                    degraded_missing_bindings =
                        (native_pre.state == ModuleActivationState::DegradedMissingBindings);
                    if (track_native_cap) {
                        b_.module_registry->record_external_capability_node(
                            make_native_extension_capability_node(mod, native_pre, native_pre.state));
                        cap_graph_dirty = true;
                    }
                }
            }

            bool native_started_this_pass = false;
            if (mod_ok) {
                if (b_.vfs && !mod.asset_root.empty()) {
                    b_.vfs->mount_directory(mod.id, mod.priority, "", mod.asset_root);
                }
                if (native_mod) {
                    mod_ok = b_.load_native_mod(mod, mod_err);
                    native_started_this_pass = mod_ok;
                }
                if (mod_ok && lua_part && b_.script_engine) {
                    b_.script_engine->set_mod_capabilities(mod.id, mod.capabilities);
                    b_.script_engine->set_mod_capability_ids(mod.id, mod.effective_capability_ids());
                    b_.script_engine->set_mod_experimental_apis(mod.id, mod.allows_experimental_apis());
                    mod_ok = b_.script_engine->execute_file(mod.id, mod.priority, mod.entry_script, &mod_err);
                }
            } else if (mod_err.empty()) {
                mod_err = failed_dep_reason.empty()
                    ? ("Required dependency '" + failed_dep_id + "' did not start")
                    : ("Required dependency '" + failed_dep_id + "' did not start (" + failed_dep_reason + ")");
                if (track_native_cap) {
                    NativeExtensionPreflightResult dep_pre{};
                    dep_pre.state = ModuleActivationState::DegradedHookFailed;
                    dep_pre.error = mod_err;
                    b_.module_registry->record_external_capability_node(
                        make_native_extension_capability_node(mod, dep_pre, ModuleActivationState::DegradedHookFailed));
                    cap_graph_dirty = true;
                }
            }

            if (b_.crash_guard) b_.crash_guard->clear_active_loading_mod();

            if (!mod_ok) {
                failed_in_pass[mod.id] = mod_err;
                teardown_mod_resources(mod.id);
                bool native_still_active = false;
                if (native_started_this_pass) {
                    const bool revoked = b_.shutdown_native_mod && b_.shutdown_native_mod(mod.id);
                    if (!revoked) {
                        active_native.emplace(mod.id, mod);
                        native_still_active = true;
                        mod_err = "Lua entry failed while native plugin remains active (restart required): " +
                                  mod_err;
                    }
                } else if (native_already_active) {
                    native_still_active = true;
                    mod_err = "Lua entry failed while native plugin remains active (restart required): " + mod_err;
                }
                if (track_native_cap && !degraded_missing_bindings) {
                    b_.module_registry->record_external_capability_node(
                        make_native_extension_capability_node(
                            mod, native_pre, ModuleActivationState::DegradedHookFailed, mod_err));
                    cap_graph_dirty = true;
                }
                const bool should_quarantine = !degraded_missing_bindings && !dependency_failed;
                if (should_quarantine && b_.crash_guard) {
                    b_.crash_guard->record_mod_error(mod.id, mod_err, true);
                }
                for (auto& st : next_states) {
                    if (st.id == mod.id) {
                        if (st.loaded && summary.loaded > 0) --summary.loaded;
                        st.loaded = false;
                        st.native_active = native_still_active;
                        st.requires_restart = native_still_active;
                        st.quarantined = should_quarantine;
                        st.last_error = mod_err;
                        if (should_quarantine) ++summary.quarantined;
                        break;
                    }
                }
            } else {
                if (native_mod) {
                    active_native.emplace(mod.id, mod);
                }
                if (track_native_cap) {
                    b_.module_registry->record_external_capability_node(
                        make_native_extension_capability_node(mod, native_pre, ModuleActivationState::Active));
                    if (!mod.provided_capabilities.empty() && b_.registry_port) {
                        b_.registry_port->add_host_capabilities(mod.provided_capabilities);
                    }
                    cap_graph_dirty = true;
                }
                if (lua_part || !native_mod) {
                    newly_user_mounted.push_back(mod.id);
                }
                if (!native_already_active) {
                    ++summary.loaded;
                }
                for (auto& st : next_states) {
                    if (st.id == mod.id) {
                        st.loaded = true;
                        st.native_active = (native_mod || native_already_active);
                        st.last_error.clear();
                        break;
                    }
                }
            }
        }
    }

    if (cap_graph_dirty && b_.on_capability_graph_changed) {
        b_.on_capability_graph_changed();
    }

    if (b_.purge_vfs_cache) {
        b_.purge_vfs_cache();
    }

    {
        std::lock_guard lock(mutex_);
        mods_ = std::move(next_states);
        known_manifests_ = std::move(scanned_manifest_map);
        mounted_user_mod_ids_ = std::move(newly_user_mounted);
        active_native_mods_ = std::move(active_native);
        if (include_protected_system_mods) {
            mounted_system_mod_ids_ = std::move(newly_sys_mounted);
        }
        eff_sandbox = recompute_all_sandbox_policies_locked();
    }

    if (b_.script_engine) b_.script_engine->set_sandbox_mode(eff_sandbox);
    if (sb_cb) sb_cb(eff_sandbox);
    summary.effective_sandbox = eff_sandbox;
    return summary;
}

SingleReloadResult HotReloadManager::reload_mod(std::string_view mod_id) {
    SingleReloadResult result{};
    if (mod_id.empty()) {
        result.error = "Empty mod_id";
        return result;
    }

    const std::string target_id(mod_id);
    std::vector<std::string> prev_mounted;
    std::vector<std::string> sys_mounted;
    std::unordered_map<std::string, bool> overrides_copy;
    std::unordered_map<std::string, uint32_t> consents_copy;
    std::unordered_map<std::string, core::ModManifest> active_native;
    std::unordered_map<std::string, ModRuntimeState> prev_state_map;
    bool server_is_official = true;
    ArkSandboxMode prev_sandbox = ARK_SANDBOX_STANDARD;
    SandboxChangedCallback sb_cb;

    {
        std::lock_guard lock(mutex_);
        server_is_official = server_is_official_;
        if (target_id == kBuiltinModManagerId) {
            result.error = "Cannot hot-reload protected system mod: " + target_id;
            result.effective_sandbox = sandbox_mode_;
            return result;
        }
        for (const auto& m : mods_) {
            prev_state_map[m.id] = m;
            if (m.id == target_id) {
                if (m.protected_mod) {
                    result.error = "Cannot hot-reload protected system mod: " + target_id;
                    result.effective_sandbox = sandbox_mode_;
                    return result;
                }
                if (m.is_native_binary) {
                    result.requires_restart = true;
                    result.error = "Native binary mods require app restart to reload: " + target_id;
                    result.effective_sandbox = sandbox_mode_;
                    return result;
                }
            }
        }
        if (active_native_mods_.contains(target_id)) {
            result.requires_restart = true;
            result.error = "Native binary mods require app restart to reload: " + target_id;
            result.effective_sandbox = sandbox_mode_;
            return result;
        }
        prev_mounted = mounted_user_mod_ids_;
        sys_mounted = mounted_system_mod_ids_;
        overrides_copy = toggle_overrides_;
        consents_copy = granted_consents_;
        active_native = active_native_mods_;
        prev_sandbox = sandbox_mode_;
        sb_cb = sandbox_cb_;
    }

    if (in_safe_mode()) {
        result.error = "Cannot reload user mods while in Safe Mode";
        result.effective_sandbox = prev_sandbox;
        return result;
    }

    // 1. Fresh scan of mods_root_dir to capture any disk edits to mod.json or entry_script
    std::vector<std::string> warnings;
    auto scanned = b_.mods_root_dir.empty()
                       ? std::vector<core::ModManifest>{}
                       : ModScanner::scan_directory(b_.mods_root_dir, &warnings);
    if (b_.logger) {
        for (const auto& w : warnings) {
            b_.logger->log(ARK_LOG_WARN, "HotReload", w);
        }
    }

    std::unordered_set<std::string> sys_set(sys_mounted.begin(), sys_mounted.end());
    sys_set.insert(std::string(kBuiltinModManagerId));

    std::unordered_map<std::string, core::ModManifest> disk_manifests;
    for (auto& m : scanned) {
        if (sys_set.contains(m.id)) continue;
        disk_manifests.insert_or_assign(m.id, std::move(m));
    }

    const std::unordered_set<std::string> prev_mounted_set(prev_mounted.begin(), prev_mounted.end());
    const bool target_on_disk = disk_manifests.contains(target_id);
    if (!target_on_disk && !prev_mounted_set.contains(target_id) && !prev_state_map.contains(target_id)) {
        result.error = "Mod not found: " + target_id;
        result.effective_sandbox = prev_sandbox;
        return result;
    }
    if (target_on_disk && disk_manifests.at(target_id).is_native_entry()) {
        result.requires_restart = true;
        result.error = "Native binary mods require app restart to reload: " + target_id;
        result.effective_sandbox = prev_sandbox;
        return result;
    }

    auto is_enabled = [&](const std::string& id) -> bool {
        auto it = overrides_copy.find(id);
        return (it != overrides_copy.end()) ? it->second : true;
    };
    auto is_quarantined = [&](const std::string& id) -> bool {
        return b_.crash_guard && b_.crash_guard->is_quarantined(id);
    };

    const bool target_will_run = target_on_disk && is_enabled(target_id) && !is_quarantined(target_id);

    // 2. Compute transitive dependent closure of target_id; unrelated running mods stay untouched!
    std::unordered_set<std::string> affected_set;
    affected_set.insert(target_id);
    std::vector<std::string> bfs_queue{target_id};
    for (size_t qi = 0; qi < bfs_queue.size(); ++qi) {
        const std::string cur = bfs_queue[qi];
        for (const auto& [cand_id, m] : disk_manifests) {
            if (affected_set.contains(cand_id) || m.is_native_entry() || active_native.contains(cand_id)) {
                continue;
            }
            const bool depends_on_cur = std::any_of(
                m.dependencies.begin(), m.dependencies.end(),
                [&](const core::ModDependency& dep) { return dep.id == cur; });
            if (!depends_on_cur) continue;
            if (prev_mounted_set.contains(cand_id) ||
                (target_will_run && is_enabled(cand_id) && !is_quarantined(cand_id))) {
                affected_set.insert(cand_id);
                bfs_queue.push_back(cand_id);
            }
        }
    }

    std::vector<std::string> unaffected_mounted;
    unaffected_mounted.reserve(prev_mounted.size());
    for (const auto& mid : prev_mounted) {
        if (!affected_set.contains(mid)) {
            unaffected_mounted.push_back(mid);
        }
    }
    result.unaffected_ids = unaffected_mounted;

    // 3. Tear down ONLY mounted mods in affected_set in reverse load order (dependents before dependencies)
    for (auto it = prev_mounted.rbegin(); it != prev_mounted.rend(); ++it) {
        if (affected_set.contains(*it)) {
            teardown_mod_resources(*it);
        }
    }
    if (b_.script_engine) {
        b_.script_engine->collect_garbage();
    }
    if (b_.purge_vfs_cache) {
        b_.purge_vfs_cache();
    }

    // 4. Filter enabled/non-quarantined/manifest-gated reload candidates
    std::unordered_set<std::string> reload_candidate_ids;
    std::unordered_map<std::string, std::string> skipped_reason;
    auto consent_for = [&](const std::string& id) -> uint32_t {
        auto it = consents_copy.find(id);
        return (it != consents_copy.end()) ? it->second : ARK_CAP_NONE;
    };
    for (const auto& aid : affected_set) {
        if (!disk_manifests.contains(aid)) continue;
        if (!is_enabled(aid) || is_quarantined(aid)) continue;
        ModRuntimeState gate_probe{};
        evaluate_manifest_gate(disk_manifests.at(aid), consent_for(aid), false, gate_probe);
        if (gate_probe.incompatible_api || gate_probe.awaiting_consent) {
            skipped_reason[aid] = gate_probe.last_error;
            continue;
        }
        reload_candidate_ids.insert(aid);
    }

    // 5. Build shared ProvidedDependency set (host-provided extensions/modules + already-live
    //    unaffected/native mods + inactive disk mods) and run ModResolver::resolve_partial()
    //    so cold boot, full reload, and single-mod reload share identical dependency semantics.
    std::vector<core::ProvidedDependency> provided_deps;
    std::unordered_set<std::string> provided_ids;
    if (b_.query_host_dependencies) {
        for (auto& hd : b_.query_host_dependencies()) {
            if (!hd.id.empty() && provided_ids.insert(hd.id).second) {
                provided_deps.push_back(std::move(hd));
            }
        }
    } else if (b_.module_registry) {
        for (const auto& node : b_.module_registry->capability_graph().modules) {
            if (node.module_id.empty() || !provided_ids.insert(node.module_id).second) continue;
            core::ProvidedDependency dep{};
            dep.id = node.module_id;
            dep.version = b_.loader_api_version;
            dep.active = node.is_active();
            dep.unavailable_reason = node.reason.empty() && !dep.active
                ? std::string(module_activation_state_name(node.state))
                : node.reason;
            provided_deps.push_back(std::move(dep));
        }
    }
    for (const auto& [nid, nm] : active_native) {
        if (reload_candidate_ids.contains(nid) || !provided_ids.insert(nid).second) continue;
        provided_deps.push_back(core::ProvidedDependency{nid, nm.version, true, {}});
    }
    for (const auto& uid : unaffected_mounted) {
        if (reload_candidate_ids.contains(uid) || !provided_ids.insert(uid).second) continue;
        core::SemVer ver{0, 0, 0};
        if (auto dit = disk_manifests.find(uid); dit != disk_manifests.end()) {
            ver = dit->second.version;
        } else if (auto pit = prev_state_map.find(uid); pit != prev_state_map.end()) {
            ver = core::SemVer::parse(pit->second.version).value_or(core::SemVer{0, 0, 0});
        }
        provided_deps.push_back(core::ProvidedDependency{uid, ver, true, {}});
    }
    for (const auto& [did, dm] : disk_manifests) {
        if (reload_candidate_ids.contains(did) || !provided_ids.insert(did).second) continue;
        core::ProvidedDependency dep{};
        dep.id = did;
        dep.version = dm.version;
        dep.active = false;
        if (!is_enabled(did)) {
            dep.unavailable_reason = "Disabled";
        } else if (is_quarantined(did)) {
            const auto q = b_.crash_guard ? b_.crash_guard->quarantine_info(did) : std::nullopt;
            dep.unavailable_reason = (q && !q->reason.empty()) ? ("Quarantined: " + q->reason) : "Quarantined";
        } else if (auto sit = skipped_reason.find(did); sit != skipped_reason.end()) {
            dep.unavailable_reason = sit->second;
        } else {
            dep.unavailable_reason = "Not active";
        }
        provided_deps.push_back(std::move(dep));
    }

    std::vector<core::ModManifest> resolve_candidates;
    resolve_candidates.reserve(reload_candidate_ids.size());
    for (const auto& rid : reload_candidate_ids) {
        resolve_candidates.push_back(disk_manifests.at(rid));
    }

    std::vector<std::string> newly_reloaded;
    std::unordered_map<std::string, std::string> failed_ids;
    std::unordered_map<std::string, std::string> error_by_id = skipped_reason;
    std::unordered_set<std::string> newly_quarantined;

    result.ok = true;
    if (!resolve_candidates.empty()) {
        auto plan = core::ModResolver::resolve_partial(
            resolve_candidates, provided_deps,
            b_.loader_api_version, core::ModManifest::current_c_abi_version(), server_is_official);

        for (const auto& rej : plan.rejected_mods) {
            failed_ids[rej.id] = rej.reason;
            error_by_id[rej.id] = rej.reason;
            if (rej.id == target_id) {
                result.ok = false;
                result.error = rej.reason;
            }
        }

        const ArkSandboxMode pre_sandbox =
            plan.offline_sandbox_required ? ARK_SANDBOX_OFFLINE : ARK_SANDBOX_STANDARD;
        if (pre_sandbox == ARK_SANDBOX_OFFLINE && prev_sandbox != ARK_SANDBOX_OFFLINE) {
            if (b_.script_engine) b_.script_engine->set_sandbox_mode(pre_sandbox);
            if (sb_cb) sb_cb(pre_sandbox);
        }

        for (const auto& mod : plan.ordered_mods) {
            if (!reload_candidate_ids.contains(mod.id)) continue;

            std::string failed_dep;
            std::string failed_dep_reason;
            for (const auto& dep : mod.dependencies) {
                if (const auto fit = failed_ids.find(dep.id); fit != failed_ids.end()) {
                    failed_dep = dep.id;
                    failed_dep_reason = fit->second;
                    break;
                }
            }
            if (!failed_dep.empty()) {
                const std::string err_msg = failed_dep_reason.empty()
                    ? ("Required dependency '" + failed_dep + "' did not start")
                    : ("Required dependency '" + failed_dep + "' did not start (" + failed_dep_reason + ")");
                failed_ids[mod.id] = err_msg;
                error_by_id[mod.id] = err_msg;
                if (mod.id == target_id) {
                    result.ok = false;
                    result.error = err_msg;
                }
                continue;
            }

            if (b_.crash_guard) b_.crash_guard->set_active_loading_mod(mod.id);
            core::CrashBreadcrumb::Scope reload_bc(mod.id, "reload.load_lua");
            bool mod_ok = true;
            std::string mod_err;
            if (b_.vfs && !mod.asset_root.empty()) {
                b_.vfs->mount_directory(mod.id, mod.priority, "", mod.asset_root);
            }
            if (b_.script_engine && !mod.entry_script.empty()) {
                b_.script_engine->set_mod_capabilities(mod.id, mod.capabilities);
                b_.script_engine->set_mod_capability_ids(mod.id, mod.effective_capability_ids());
                b_.script_engine->set_mod_experimental_apis(mod.id, mod.allows_experimental_apis());
                mod_ok = b_.script_engine->execute_file(mod.id, mod.priority, mod.entry_script, &mod_err);
            }
            if (b_.crash_guard) b_.crash_guard->clear_active_loading_mod();

            if (!mod_ok) {
                teardown_mod_resources(mod.id);
                if (b_.script_engine) b_.script_engine->collect_garbage();
                if (b_.crash_guard) {
                    b_.crash_guard->record_mod_error(mod.id, mod_err, true);
                }
                failed_ids[mod.id] = mod_err;
                newly_quarantined.insert(mod.id);
                error_by_id[mod.id] = mod_err;
                if (mod.id == target_id) {
                    result.ok = false;
                    result.error = mod_err;
                }
            } else {
                newly_reloaded.push_back(mod.id);
                result.reloaded_ids.push_back(mod.id);
            }
        }
    } else if (target_will_run && skipped_reason.contains(target_id)) {
        result.ok = false;
        result.error = skipped_reason.at(target_id);
    }

    if (b_.purge_vfs_cache) {
        b_.purge_vfs_cache();
    }

    // 6. Commit updated runtime state & recompute effective sandbox mode across all live mods
    std::unordered_set<std::string> newly_reloaded_set(newly_reloaded.begin(), newly_reloaded.end());
    ArkSandboxMode final_sandbox = ARK_SANDBOX_STANDARD;
    {
        std::lock_guard lock(mutex_);
        // Update or insert ModRuntimeState for every mod in affected_set
        for (const auto& aid : affected_set) {
            auto it = std::find_if(mods_.begin(), mods_.end(),
                                   [&](const ModRuntimeState& s) { return s.id == aid; });
            if (!disk_manifests.contains(aid)) {
                known_manifests_.erase(aid);
                if (it != mods_.end()) mods_.erase(it);
                continue;
            }
            const auto& m = disk_manifests.at(aid);
            known_manifests_.insert_or_assign(aid, m);
            ModRuntimeState st;
            st.id = m.id;
            st.name = m.name.empty() ? m.id : m.name;
            st.version = std::to_string(m.version.major) + "." +
                         std::to_string(m.version.minor) + "." +
                         std::to_string(m.version.patch);
            st.priority = m.priority;
            st.enabled = is_enabled(aid);
            st.loaded = newly_reloaded_set.contains(aid);
            st.quarantined = newly_quarantined.contains(aid) || is_quarantined(aid);
            st.protected_mod = false;
            st.is_native_binary = false;
            st.requires_restart = false;
            st.mod_dir = derive_mod_dir(m);
            st.asset_root = m.asset_root;
            st.entry_script = m.entry_script;
            st.native_entry = m.effective_native_entry();
            st.capabilities = m.capabilities;
            evaluate_manifest_gate(m, consent_for(aid), false, st);
            if (auto eit = error_by_id.find(aid); eit != error_by_id.end()) {
                st.last_error = eit->second;
            } else if (st.quarantined && b_.crash_guard) {
                if (auto q = b_.crash_guard->quarantine_info(aid)) st.last_error = q->reason;
            }
            if (it != mods_.end()) {
                *it = std::move(st);
            } else {
                mods_.push_back(std::move(st));
            }
        }

        mounted_user_mod_ids_ = unaffected_mounted;
        mounted_user_mod_ids_.insert(mounted_user_mod_ids_.end(), newly_reloaded.begin(), newly_reloaded.end());

        final_sandbox = recompute_all_sandbox_policies_locked();
    }

    if (b_.script_engine) b_.script_engine->set_sandbox_mode(final_sandbox);
    if (sb_cb) sb_cb(final_sandbox);
    result.effective_sandbox = final_sandbox;
    return result;
}

bool HotReloadManager::set_mod_enabled(std::string_view mod_id, bool enabled) {
    bool found = false;
    bool is_native = false;
    {
        std::lock_guard lock(mutex_);
        for (auto& m : mods_) {
            if (m.id == mod_id) {
                if (m.protected_mod) {
                    // Built-in protected system mods (like ark.mod_manager) CANNOT be disabled!
                    return false;
                }
                found = true;
                is_native = m.is_native_binary;
                m.enabled = enabled;
                if (is_native) m.requires_restart = true;
                break;
            }
        }
        if (!found) return false;
        toggle_overrides_[std::string(mod_id)] = enabled;
        save_toggle_overrides_locked();
    }

    if (enabled && b_.crash_guard) {
        b_.crash_guard->clear_quarantine(mod_id);
    }

    if (!is_native) {
        (void)reload_mod(mod_id);
    }
    return true;
}

bool HotReloadManager::grant_mod_permissions(std::string_view mod_id,
                                             uint32_t mask,
                                             bool auto_reload) {
    bool is_native = false;
    bool should_reload = false;
    {
        std::lock_guard lock(mutex_);
        auto it = std::find_if(mods_.begin(), mods_.end(),
                               [&](const ModRuntimeState& m) { return m.id == mod_id; });
        if (it == mods_.end() || it->protected_mod) return false;
        const uint32_t req = it->high_risk_capabilities;
        const uint32_t to_grant = (mask == 0xFFFFFFFFu) ? req : (mask & req);
        granted_consents_[it->id] |= to_grant;
        it->granted_capabilities = granted_consents_[it->id] & req;
        const uint32_t remaining = req & ~it->granted_capabilities;
        it->awaiting_consent = (b_.enforce_permission_consent && it->manifest_version >= 2 && remaining != 0);
        it->pending_permissions = core::ModManifest::capability_names(remaining);
        is_native = it->is_native_binary;
        if (is_native && !it->awaiting_consent && !it->incompatible_api && it->enabled && !it->loaded) {
            it->requires_restart = true;
        }
        should_reload = auto_reload && !is_native && it->enabled && !it->incompatible_api;
        save_toggle_overrides_locked();
    }
    if (should_reload) {
        (void)reload_mod(mod_id);
    }
    return true;
}

bool HotReloadManager::revoke_mod_permissions(std::string_view mod_id, bool auto_reload) {
    bool is_native = false;
    {
        std::lock_guard lock(mutex_);
        auto it = std::find_if(mods_.begin(), mods_.end(),
                               [&](const ModRuntimeState& m) { return m.id == mod_id; });
        if (it == mods_.end() || it->protected_mod) return false;
        is_native = it->is_native_binary;
        granted_consents_.erase(it->id);
        it->granted_capabilities = 0;
        if (b_.enforce_permission_consent && it->manifest_version >= 2 && it->high_risk_capabilities != 0) {
            it->awaiting_consent = true;
            it->pending_permissions = core::ModManifest::capability_names(it->high_risk_capabilities);
            if (is_native && it->loaded) it->requires_restart = true;
        }
        save_toggle_overrides_locked();
    }
    if (auto_reload && !is_native) {
        (void)reload_mod(mod_id);
    }
    return true;
}

uint32_t HotReloadManager::granted_mod_permissions(std::string_view mod_id) const {
    std::lock_guard lock(mutex_);
    auto it = granted_consents_.find(std::string(mod_id));
    return (it != granted_consents_.end()) ? it->second : ARK_CAP_NONE;
}

bool HotReloadManager::import_mod(std::string_view source_dir, std::string* out_error) {
    if (source_dir.empty() || b_.mods_root_dir.empty()) {
        if (out_error) *out_error = "Invalid import source or mods directory";
        return false;
    }

    const fs::path src(source_dir);
    std::error_code ec;
    if (!fs::is_directory(src, ec)) {
        if (out_error) *out_error = "Import path is not a directory";
        return false;
    }

    const fs::path manifest_path = src / "mod.json";
    if (!fs::is_regular_file(manifest_path, ec)) {
        if (out_error) *out_error = "Missing mod.json in import directory";
        return false;
    }

    std::ifstream ifs(manifest_path, std::ios::binary);
    std::string json((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
    std::string parse_err;
    auto parsed = ModScanner::parse_manifest_json(json, src.generic_string(), &parse_err);
    if (!parsed) {
        if (out_error) *out_error = "Invalid mod.json: " + parse_err;
        return false;
    }
    const std::string& mod_id = parsed->manifest.id;
    if (!is_safe_mod_folder_name(mod_id)) {
        if (out_error) *out_error = "Unsafe mod id for installation: " + mod_id;
        return false;
    }

    // Refuse overwriting a protected built-in system mod ID or active native mod.
    if (mod_id == kBuiltinModManagerId) {
        if (out_error) *out_error = "Cannot overwrite protected system mod: " + mod_id;
        return false;
    }
    fs::path existing_prior_dir;
    {
        std::lock_guard lock(mutex_);
        for (const auto& m : mods_) {
            if (m.id == mod_id) {
                if (m.protected_mod) {
                    if (out_error) *out_error = "Cannot overwrite protected system mod: " + mod_id;
                    return false;
                }
                if (!m.mod_dir.empty()) {
                    existing_prior_dir = fs::path(m.mod_dir);
                }
            }
        }
        if (active_native_mods_.contains(mod_id)) {
            if (out_error) *out_error = "Disable the running native mod and restart before replacing it";
            return false;
        }
    }

    const fs::path root(b_.mods_root_dir);
    fs::create_directories(root, ec);
    const fs::path root_canon = fs::weakly_canonical(root, ec);
    const fs::path dst = root / mod_id;
    if (paths_refer_to_same_dir(src, dst)) {
        if (out_error) *out_error = "Import source is already the active installation directory";
        return false;
    }

    InstallBatchItem item{};
    item.id = mod_id;
    item.src_dir = src;
    item.dst_dir = dst;
    if (!existing_prior_dir.empty()) {
        std::error_code p_ec;
        const fs::path prior_canon = fs::weakly_canonical(existing_prior_dir, p_ec);
        if (!p_ec && is_strictly_inside_root(prior_canon, root_canon) &&
            !paths_refer_to_same_dir(prior_canon, dst) && fs::exists(prior_canon, p_ec)) {
            item.prior_dir = prior_canon;
        }
    }

    const fs::path tx_dir = root / (".ark_tx_" + std::to_string(next_archive_stage_seq()));
    fs::create_directories(tx_dir / "new", ec);
    fs::create_directories(tx_dir / "bak_dst", ec);
    fs::create_directories(tx_dir / "bak_prior", ec);
    if (ec) {
        if (out_error) *out_error = "Failed to prepare staging directory: " + ec.message();
        return false;
    }
    item.staged_dir = tx_dir / "new" / mod_id;
    item.backup_dst_dir = tx_dir / "bak_dst" / mod_id;
    item.backup_prior_dir = tx_dir / "bak_prior" / mod_id;

    // Phase 1: stage complete copy on the target filesystem before touching live installation.
    std::string stage_err;
    bool staged_ok = false;
    if (b_.stage_mod_dir) {
        staged_ok = b_.stage_mod_dir(mod_id, src.generic_string(), item.staged_dir.generic_string(), stage_err);
    } else {
        fs::copy(src, item.staged_dir, fs::copy_options::recursive | fs::copy_options::overwrite_existing, ec);
        staged_ok = !ec;
        if (ec) stage_err = ec.message();
    }
    if (!staged_ok || !fs::is_regular_file(item.staged_dir / "mod.json", ec)) {
        fs::remove_all(tx_dir, ec);
        if (out_error) {
            *out_error = "Failed to copy mod files: " +
                         (stage_err.empty() ? "staged mod.json missing" : stage_err);
        }
        return false;
    }

    // Phase 2: persist rollback journal, tear down runtime resources, and atomically swap directories.
    const fs::path journal_path = tx_dir / "tx_journal.dat";
    const std::vector<InstallBatchItem> single_batch{item};
    if (!save_install_tx_journal(journal_path, "swapping", {}, single_batch)) {
        fs::remove_all(tx_dir, ec);
        if (out_error) *out_error = "Failed to write install transaction journal";
        return false;
    }

    auto rename_step = [&](const fs::path& from, const fs::path& to, std::string& err_out) -> bool {
        if (b_.rename_mod_dir) {
            return b_.rename_mod_dir(mod_id, from.generic_string(), to.generic_string(), err_out);
        }
        std::error_code r_ec;
        fs::rename(from, to, r_ec);
        if (r_ec) {
            err_out = r_ec.message();
            return false;
        }
        return true;
    };

    teardown_mod_resources(mod_id);
    std::string swap_err;
    bool swap_ok = true;
    if (!item.prior_dir.empty() && fs::exists(item.prior_dir, ec)) {
        if (!rename_step(item.prior_dir, item.backup_prior_dir, swap_err)) {
            swap_ok = false;
        } else {
            item.moved_prior = true;
        }
    }
    if (swap_ok && fs::exists(dst, ec)) {
        if (!rename_step(dst, item.backup_dst_dir, swap_err)) {
            swap_ok = false;
        } else {
            item.moved_dst = true;
        }
    }
    if (swap_ok) {
        if (!rename_step(item.staged_dir, dst, swap_err)) {
            swap_ok = false;
        } else {
            item.installed_new = true;
        }
    }

    if (!swap_ok) {
        bool all_restored = true;
        std::error_code rb_ec;
        if (item.installed_new) {
            fs::rename(dst, item.staged_dir, rb_ec);
            if (rb_ec) {
                rb_ec.clear();
                fs::remove_all(dst, rb_ec);
            }
        }
        if (item.moved_dst) {
            rb_ec.clear();
            fs::rename(item.backup_dst_dir, dst, rb_ec);
            if (rb_ec) all_restored = false;
        }
        if (item.moved_prior) {
            rb_ec.clear();
            fs::create_directories(item.prior_dir.parent_path(), rb_ec);
            fs::rename(item.backup_prior_dir, item.prior_dir, rb_ec);
            if (rb_ec) all_restored = false;
        }
        if (all_restored) {
            fs::remove_all(tx_dir, rb_ec);
        }
        reload_all_mods();
        if (out_error) {
            *out_error = "Failed to replace existing mod folder: " +
                         (swap_err.empty() ? mod_id : swap_err);
        }
        return false;
    }

    // Phase 3: mark committed and clean up backups & empty prior parents.
    (void)save_install_tx_journal(journal_path, "committed", {}, single_batch);
    if (item.moved_prior) {
        prune_empty_ancestors(item.prior_dir.parent_path(), root_canon);
    }
    fs::remove_all(tx_dir, ec);

    {
        std::lock_guard lock(mutex_);
        toggle_overrides_[mod_id] = true;
        save_toggle_overrides_locked();
    }
    if (b_.crash_guard) {
        b_.crash_guard->clear_quarantine(mod_id);
    }

    reload_all_mods();
    if (b_.logger) {
        b_.logger->log(ARK_LOG_INFO, "HotReload", "Imported mod '" + mod_id + "' from " + src.generic_string());
    }
    return true;
}

ArchiveImportResult HotReloadManager::import_mod_archive(std::string_view zip_path,
                                                         std::string_view display_name) {
    ArchiveImportResult result{};
    if (zip_path.empty() || b_.mods_root_dir.empty()) {
        result.error = "Invalid archive path or mods directory";
        return result;
    }

    std::error_code ec;
    const fs::path src_zip(zip_path);
    if (!fs::is_regular_file(src_zip, ec)) {
        result.error = "Archive file does not exist";
        return result;
    }

    const fs::path stage_parent = !b_.import_dir.empty() ? fs::path(b_.import_dir) : fs::path(b_.mods_root_dir);
    fs::create_directories(stage_parent, ec);
    const uint64_t seq = next_archive_stage_seq();
    const fs::path stage_root = stage_parent / (".ark_zip_stage_" + std::to_string(seq));
    ScopedDirCleanup cleanup{stage_root};

    const fs::path outer_dir = stage_root / "outer";
    if (data::AmodPackageVerifier::has_amod_extension(src_zip)) {
        std::vector<AmodTrustedPublisher> pubs_copy;
        {
            std::lock_guard lock(mutex_);
            pubs_copy = trusted_publishers_;
        }
        const auto store = build_trust_store(pubs_copy);
        data::AmodVerifyOptions vopts;
        vopts.loader_api_version = b_.loader_api_version;
        vopts.require_trusted_signature = b_.require_trusted_amod_signatures;
        vopts.extract_payload = true;
        const auto vres = data::AmodPackageVerifier::verify_package(src_zip, outer_dir, &store, vopts);
        if (!vres.ok) {
            result.error = vres.error.empty() ? "Signed .amod verification failed" : vres.error;
            return result;
        }
        // Automatically route signed `package_type: "profile"` .amod packages into profiles_dir.
        if (vres.metadata.package_type == data::AmodPackageType::Profile) {
            const auto pres = install_profile_package(zip_path);
            if (!pres.ok) {
                result.error = pres.error;
                return result;
            }
            result.imported_count = 1;
            result.requires_restart = true;
            result.installed_profile_id = pres.profile_id;
            result.installed_profile_path = pres.installed_path;
            result.imported_ids.push_back(pres.profile_id);
            return result;
        }
    } else {
        const auto outer_res = SecureZipExtractor::extract(src_zip.string(), outer_dir.string());
        if (!outer_res.ok) {
            result.error = outer_res.error.empty() ? "Failed to extract ZIP archive" : outer_res.error;
            return result;
        }
    }

    struct DiscoveredMod {
        std::string id;
        fs::path src_dir;
    };
    std::vector<DiscoveredMod> discovered;
    std::unordered_set<std::string> seen_ids;
    size_t nested_zip_count = 0;
    size_t nested_extract_seq = 0;
    std::string first_err;

    auto register_mod_dir = [&](const fs::path& mod_dir) -> bool {
        const fs::path manifest_path = mod_dir / "mod.json";
        std::ifstream ifs(manifest_path, std::ios::binary);
        if (!ifs) {
            if (first_err.empty()) first_err = "Failed to open mod.json";
            return false;
        }
        std::string json((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
        std::string parse_err;
        auto parsed = ModScanner::parse_manifest_json(json, mod_dir.generic_string(), &parse_err);
        if (!parsed) {
            if (first_err.empty()) first_err = "Invalid mod.json: " + parse_err;
            return false;
        }
        const std::string& mod_id = parsed->manifest.id;
        if (!is_safe_mod_folder_name(mod_id)) {
            if (first_err.empty()) first_err = "Unsafe mod id: " + mod_id;
            return false;
        }
        if (seen_ids.insert(mod_id).second) {
            discovered.push_back(DiscoveredMod{mod_id, mod_dir});
        }
        return true;
    };

    constexpr int kMaxDirDepth = 6;
    constexpr int kMaxZipDepth = 2;

    auto collect_from_dir = [&](auto&& self, const fs::path& dir, int dir_depth, int zip_depth) -> void {
        if (dir_depth > kMaxDirDepth) return;
        std::error_code f_ec;
        if (fs::is_regular_file(dir / "mod.json", f_ec)) {
            (void)register_mod_dir(dir);
            return;
        }

        std::vector<fs::path> subdirs;
        std::vector<fs::path> zip_files;
        std::error_code it_ec;
        for (const auto& entry : fs::directory_iterator(dir, it_ec)) {
            std::error_code e_ec;
            if (entry.is_symlink(e_ec)) continue;
            const std::string fname = entry.path().filename().string();
            if (fname.empty() || fname[0] == '.' || fname == "__MACOSX") continue;
            if (entry.is_directory(e_ec)) {
                subdirs.push_back(entry.path());
            } else if (entry.is_regular_file(e_ec) && has_zip_extension(entry.path())) {
                zip_files.push_back(entry.path());
            }
        }
        std::sort(subdirs.begin(), subdirs.end());
        std::sort(zip_files.begin(), zip_files.end());

        for (const auto& sub : subdirs) {
            self(self, sub, dir_depth + 1, zip_depth);
        }

        if (zip_depth < kMaxZipDepth) {
            for (const auto& zf : zip_files) {
                ++nested_zip_count;
                const fs::path inner_dir = stage_root / ("inner_" + std::to_string(++nested_extract_seq));
                const auto inner_res = SecureZipExtractor::extract(zf.string(), inner_dir.string());
                if (!inner_res.ok) {
                    if (first_err.empty()) {
                        first_err = "Nested ZIP error (" + zf.filename().string() + "): " + inner_res.error;
                    }
                    continue;
                }
                self(self, inner_dir, 0, zip_depth + 1);
            }
        }
    };

    collect_from_dir(collect_from_dir, outer_dir, 0, 0);

    if (discovered.empty() || !first_err.empty()) {
        result.error = first_err.empty() ? "No valid mod.json found in ZIP archive" : first_err;
        return result;
    }

    // Atomic validation before touching mods_root_dir
    std::unordered_map<std::string, std::string> existing_mod_dirs;
    {
        std::lock_guard lock(mutex_);
        for (const auto& dm : discovered) {
            if (dm.id == kBuiltinModManagerId) {
                result.error = "Cannot overwrite protected system mod: " + dm.id;
                return result;
            }
            for (const auto& m : mods_) {
                if (m.id == dm.id) {
                    if (m.protected_mod) {
                        result.error = "Cannot overwrite protected system mod: " + dm.id;
                        return result;
                    }
                    if (!m.mod_dir.empty()) {
                        existing_mod_dirs[m.id] = m.mod_dir;
                    }
                }
            }
            if (active_native_mods_.contains(dm.id)) {
                result.error = "Disable running native mod and restart before replacing: " + dm.id;
                return result;
            }
        }
    }

    // Routing policy:
    //  - Single-mod ZIP (1 mod, no nested ZIPs) -> directly in main mods/<mod_id>/
    //  - Multi-mod folder ZIP or nested ZIP-of-ZIPs -> 2nd-level subfolder mods/<archive_stem>/<mod_id>/
    const bool use_group_subdir = (discovered.size() > 1 || nested_zip_count > 0);
    fs::path root_dir(b_.mods_root_dir);
    fs::create_directories(root_dir, ec);
    const fs::path root_canon = fs::weakly_canonical(root_dir, ec);
    fs::path install_base = root_dir;
    std::string pending_target_subdir;
    fs::path created_group_dir;

    if (use_group_subdir) {
        std::string stem;
        if (!display_name.empty()) {
            stem = fs::path(std::string(display_name)).stem().string();
        }
        if (stem.empty()) {
            stem = src_zip.stem().string();
        }
        pending_target_subdir = sanitize_group_folder_name(stem);
        install_base /= pending_target_subdir;
        if (!fs::exists(install_base, ec)) {
            created_group_dir = install_base;
        }
    }

    // Package-level atomic install transaction:
    //   Phase 1: stage ALL discovered members onto the target filesystem before touching any live mod.
    //   Phase 2: persist rollback journal, back up existing/prior dirs, and swap all members; on ANY failure
    //            roll back EVERY swapped member so no partial/half-updated package state can remain.
    //   Phase 3: mark journal committed, prune empty prior ancestors, and remove transaction dir.
    const fs::path tx_dir = root_dir / (".ark_tx_" + std::to_string(next_archive_stage_seq()));
    fs::create_directories(tx_dir / "new", ec);
    fs::create_directories(tx_dir / "bak_dst", ec);
    fs::create_directories(tx_dir / "bak_prior", ec);
    if (ec) {
        result.error = "Failed to prepare staging directory: " + ec.message();
        return result;
    }

    std::vector<InstallBatchItem> batch;
    batch.reserve(discovered.size());
    for (const auto& dm : discovered) {
        InstallBatchItem item{};
        item.id = dm.id;
        item.src_dir = dm.src_dir;
        item.dst_dir = install_base / dm.id;
        item.staged_dir = tx_dir / "new" / dm.id;
        item.backup_dst_dir = tx_dir / "bak_dst" / dm.id;
        item.backup_prior_dir = tx_dir / "bak_prior" / dm.id;
        if (auto it = existing_mod_dirs.find(dm.id); it != existing_mod_dirs.end()) {
            std::error_code p_ec;
            const fs::path prev_canon = fs::weakly_canonical(it->second, p_ec);
            if (!p_ec && is_strictly_inside_root(prev_canon, root_canon) &&
                !paths_refer_to_same_dir(prev_canon, item.dst_dir) && fs::exists(prev_canon, p_ec)) {
                item.prior_dir = prev_canon;
            }
        }
        batch.push_back(std::move(item));
    }

    for (const auto& item : batch) {
        std::string stage_err;
        bool staged_ok = false;
        if (b_.stage_mod_dir) {
            staged_ok = b_.stage_mod_dir(
                item.id, item.src_dir.generic_string(), item.staged_dir.generic_string(), stage_err);
        } else {
            ec.clear();
            fs::copy(item.src_dir, item.staged_dir,
                     fs::copy_options::recursive | fs::copy_options::overwrite_existing, ec);
            staged_ok = !ec;
            if (ec) stage_err = ec.message();
        }
        if (!staged_ok || !fs::is_regular_file(item.staged_dir / "mod.json", ec)) {
            fs::remove_all(tx_dir, ec);
            result.error = "Failed to copy mod '" + item.id + "': " +
                           (stage_err.empty() ? "staged mod.json missing" : stage_err);
            return result;
        }
    }

    if (use_group_subdir) {
        fs::create_directories(install_base, ec);
        if (ec) {
            fs::remove_all(tx_dir, ec);
            result.error = "Failed to create target mod folder: " + ec.message();
            return result;
        }
    }

    const fs::path journal_path = tx_dir / "tx_journal.dat";
    if (!save_install_tx_journal(journal_path, "swapping", created_group_dir, batch)) {
        if (!created_group_dir.empty()) prune_empty_ancestors(created_group_dir, root_canon);
        fs::remove_all(tx_dir, ec);
        result.error = "Failed to write install transaction journal";
        return result;
    }

    for (const auto& item : batch) {
        teardown_mod_resources(item.id);
    }

    auto rename_step = [&](std::string_view mod_id, const fs::path& from, const fs::path& to,
                           std::string& err_out) -> bool {
        if (b_.rename_mod_dir) {
            return b_.rename_mod_dir(mod_id, from.generic_string(), to.generic_string(), err_out);
        }
        std::error_code r_ec;
        fs::rename(from, to, r_ec);
        if (r_ec) {
            err_out = r_ec.message();
            return false;
        }
        return true;
    };

    bool swap_ok = true;
    std::string swap_err;
    size_t swap_limit = 0;
    for (size_t i = 0; i < batch.size(); ++i) {
        swap_limit = i + 1;
        auto& item = batch[i];
        std::string step_err;
        if (!item.prior_dir.empty() && fs::exists(item.prior_dir, ec)) {
            if (!rename_step(item.id, item.prior_dir, item.backup_prior_dir, step_err)) {
                swap_ok = false;
                swap_err = "Failed to back up previous installation of '" + item.id + "': " + step_err;
                break;
            }
            item.moved_prior = true;
        }
        if (fs::exists(item.dst_dir, ec)) {
            if (!rename_step(item.id, item.dst_dir, item.backup_dst_dir, step_err)) {
                swap_ok = false;
                swap_err = "Failed to replace existing mod folder '" + item.id + "': " + step_err;
                break;
            }
            item.moved_dst = true;
        }
        if (!rename_step(item.id, item.staged_dir, item.dst_dir, step_err)) {
            swap_ok = false;
            swap_err = "Failed to activate updated mod '" + item.id + "': " + step_err;
            break;
        }
        item.installed_new = true;
    }

    if (!swap_ok) {
        bool all_restored = true;
        for (size_t rev = swap_limit; rev > 0; --rev) {
            auto& item = batch[rev - 1];
            std::error_code rb_ec;
            if (item.installed_new) {
                fs::rename(item.dst_dir, item.staged_dir, rb_ec);
                if (rb_ec) {
                    rb_ec.clear();
                    fs::remove_all(item.dst_dir, rb_ec);
                }
            }
            if (item.moved_dst) {
                rb_ec.clear();
                fs::create_directories(item.dst_dir.parent_path(), rb_ec);
                fs::rename(item.backup_dst_dir, item.dst_dir, rb_ec);
                if (rb_ec) all_restored = false;
            }
            if (item.moved_prior) {
                rb_ec.clear();
                fs::create_directories(item.prior_dir.parent_path(), rb_ec);
                fs::rename(item.backup_prior_dir, item.prior_dir, rb_ec);
                if (rb_ec) all_restored = false;
            }
        }
        if (!created_group_dir.empty()) {
            prune_empty_ancestors(created_group_dir, root_canon);
        }
        if (all_restored) {
            fs::remove_all(tx_dir, ec);
        }
        reload_all_mods();
        result.error = swap_err.empty() ? "Failed to commit archive install transaction" : swap_err;
        return result;
    }

    (void)save_install_tx_journal(journal_path, "committed", created_group_dir, batch);
    for (const auto& item : batch) {
        if (item.moved_prior) {
            prune_empty_ancestors(item.prior_dir.parent_path(), root_canon);
        }
        result.imported_ids.push_back(item.id);
    }
    fs::remove_all(tx_dir, ec);

    result.target_subdir = pending_target_subdir;
    {
        std::lock_guard lock(mutex_);
        for (const auto& id : result.imported_ids) {
            toggle_overrides_[id] = true;
        }
        save_toggle_overrides_locked();
    }
    if (b_.crash_guard) {
        for (const auto& id : result.imported_ids) {
            b_.crash_guard->clear_quarantine(id);
        }
    }

    result.imported_count = result.imported_ids.size();
    reload_all_mods();
    if (b_.logger) {
        b_.logger->log(ARK_LOG_INFO, "HotReload",
                       "Imported " + std::to_string(result.imported_count) + " mod(s) from archive '" +
                           src_zip.filename().string() + "'" +
                           (result.target_subdir.empty() ? " into mods/" : (" into mods/" + result.target_subdir + "/")));
    }
    return result;
}

size_t HotReloadManager::import_pending_mods(std::string* out_error) {
    if (b_.import_dir.empty()) {
        if (out_error) *out_error = "Import staging directory not configured";
        return 0;
    }
    std::error_code ec;
    fs::create_directories(b_.import_dir, ec);
    if (!fs::is_directory(b_.import_dir, ec)) return 0;

    size_t imported = 0;
    std::string last_err;
    std::vector<fs::path> entries;
    for (const auto& entry : fs::directory_iterator(b_.import_dir, ec)) {
        const std::string fname = entry.path().filename().string();
        if (fname.empty() || fname[0] == '.') continue;
        entries.push_back(entry.path());
    }
    std::sort(entries.begin(), entries.end());

    for (const auto& path : entries) {
        std::error_code e_ec;
        if (fs::is_directory(path, e_ec)) {
            std::string err;
            if (import_mod(path.generic_string(), &err)) {
                ++imported;
                std::error_code rm_ec;
                fs::remove_all(path, rm_ec);
            } else if (!err.empty()) {
                last_err = err;
            }
        } else if (fs::is_regular_file(path, e_ec) && has_archive_extension(path)) {
            const auto res = import_mod_archive(path.generic_string());
            if (res.error.empty() && res.imported_count > 0) {
                imported += res.imported_count;
                std::error_code rm_ec;
                fs::remove(path, rm_ec);
            } else if (!res.error.empty()) {
                last_err = res.error;
            }
        }
    }
    if (imported == 0 && out_error) {
        *out_error = last_err.empty() ? "No valid mods found in import folder" : last_err;
    }
    return imported;
}

bool HotReloadManager::delete_mod(std::string_view mod_id, std::string* out_error) {
    if (!is_safe_mod_folder_name(mod_id) || b_.mods_root_dir.empty()) {
        if (out_error) *out_error = "Invalid mod_id";
        return false;
    }

    std::string target_dir;
    {
        std::lock_guard lock(mutex_);
        bool found = false;
        for (const auto& m : mods_) {
            if (m.id == mod_id) {
                if (m.protected_mod) {
                    if (out_error) *out_error = "Cannot delete protected built-in mod";
                    return false;
                }
                if (active_native_mods_.contains(m.id)) {
                    if (out_error) *out_error = "Disable the running native mod and restart before deleting it";
                    return false;
                }
                found = true;
                target_dir = m.mod_dir;
                break;
            }
        }
        if (!found) {
            if (out_error) *out_error = "Mod not found";
            return false;
        }
    }

    // Strict containment check: ONLY allow deleting folders strictly inside mods_root_dir!
    std::error_code ec;
    const fs::path root_canon = fs::weakly_canonical(b_.mods_root_dir, ec);
    const fs::path target_canon = fs::weakly_canonical(target_dir, ec);
    if (!is_strictly_inside_root(target_canon, root_canon)) {
        if (out_error) *out_error = "Refused deletion outside mods directory";
        return false;
    }

    const fs::path parent_dir = target_canon.parent_path();
    teardown_mod_resources(mod_id);
    fs::remove_all(target_canon, ec);
    if (ec) {
        if (out_error) *out_error = "Failed to delete mod files: " + ec.message();
        return false;
    }
    prune_empty_ancestors(parent_dir, root_canon);

    {
        std::lock_guard lock(mutex_);
        toggle_overrides_.erase(std::string(mod_id));
        granted_consents_.erase(std::string(mod_id));
        save_toggle_overrides_locked();
    }
    if (b_.crash_guard) {
        b_.crash_guard->clear_quarantine(mod_id);
    }

    reload_all_mods();
    if (b_.logger) {
        b_.logger->log(ARK_LOG_INFO, "HotReload", "Deleted user mod '" + std::string(mod_id) + "'");
    }
    return true;
}

bool HotReloadManager::rollback_and_quarantine(std::string_view mod_id, std::string_view reason) {
    if (mod_id.empty()) return false;
    bool had_active_native = false;
    {
        std::lock_guard lock(mutex_);
        for (const auto& m : mods_) {
            if (m.id != mod_id) continue;
            if (m.protected_mod) return false;
            had_active_native = m.native_active || active_native_mods_.contains(m.id);
            break;
        }
        if (!had_active_native) {
            had_active_native = active_native_mods_.contains(std::string(mod_id));
        }
    }

    teardown_mod_resources(mod_id);
    bool native_still_active = false;
    if (had_active_native) {
        const bool revoked = b_.shutdown_native_mod && b_.shutdown_native_mod(mod_id);
        native_still_active = !revoked;
    }
    if (b_.script_engine) {
        b_.script_engine->collect_garbage();
    }
    if (b_.purge_vfs_cache) {
        b_.purge_vfs_cache();
    }
    const std::string effective_reason = native_still_active
        ? ("Quarantined while native plugin remains active (restart required): " + std::string(reason))
        : std::string(reason);
    if (b_.crash_guard) {
        b_.crash_guard->record_mod_error(mod_id, effective_reason, true);
    }
    ArkSandboxMode next_sandbox = ARK_SANDBOX_STANDARD;
    SandboxChangedCallback sb_cb;
    bool sandbox_changed = false;
    {
        std::lock_guard lock(mutex_);
        if (had_active_native && !native_still_active) {
            active_native_mods_.erase(std::string(mod_id));
        }
        for (auto& m : mods_) {
            if (m.id == mod_id) {
                m.loaded = false;
                m.native_active = native_still_active;
                m.quarantined = true;
                m.requires_restart = native_still_active;
                m.last_error = effective_reason;
                if (native_still_active) {
                    m.enabled = false;
                    toggle_overrides_[m.id] = false;
                    save_toggle_overrides_locked();
                }
                break;
            }
        }
        mounted_user_mod_ids_.erase(
            std::remove(mounted_user_mod_ids_.begin(), mounted_user_mod_ids_.end(), std::string(mod_id)),
            mounted_user_mod_ids_.end());
        const ArkSandboxMode prev_sb = sandbox_mode_;
        next_sandbox = recompute_all_sandbox_policies_locked();
        if (next_sandbox != prev_sb) {
            sandbox_changed = true;
            sb_cb = sandbox_cb_;
        }
    }
    if (sandbox_changed) {
        if (b_.script_engine) b_.script_engine->set_sandbox_mode(next_sandbox);
        if (sb_cb) sb_cb(next_sandbox);
    }
    return true;
}

void HotReloadManager::set_server_environment(bool is_official,
                                              ArkNetworkMode network_mode,
                                              std::string_view connected_url) {
    ArkSandboxMode next_sandbox = ARK_SANDBOX_STANDARD;
    bool sandbox_changed = false;
    SandboxChangedCallback sb_cb;
    {
        std::lock_guard lock(mutex_);
        server_is_official_ = is_official;
        server_network_mode_ = network_mode;
        if (!connected_url.empty()) {
            connected_server_url_ = std::string(connected_url);
        } else if (is_official && network_mode == ARK_NET_MODE_OFFICIAL) {
            connected_server_url_.clear();
        }
        const ArkSandboxMode prev_sb = sandbox_mode_;
        next_sandbox = recompute_all_sandbox_policies_locked();
        if (next_sandbox != prev_sb) {
            sandbox_changed = true;
            sb_cb = sandbox_cb_;
        }
    }
    if (sandbox_changed) {
        if (b_.script_engine) b_.script_engine->set_sandbox_mode(next_sandbox);
        if (sb_cb) sb_cb(next_sandbox);
    }
}

ServerEnvironmentInfo HotReloadManager::server_environment() const {
    std::lock_guard lock(mutex_);
    return ServerEnvironmentInfo{server_is_official_, server_network_mode_, connected_server_url_};
}

void HotReloadManager::report_mod_high_risk_edit(std::string_view mod_id, std::string_view reason) {
    if (mod_id.empty() || mod_id == kBuiltinModManagerId) return;
    ArkSandboxMode next_sandbox = ARK_SANDBOX_STANDARD;
    bool sandbox_changed = false;
    SandboxChangedCallback sb_cb;
    {
        std::lock_guard lock(mutex_);
        high_risk_edit_mods_[std::string(mod_id)] =
            reason.empty() ? "检测到判定或上传数据包高风险修改 (EDIT)" : std::string(reason);
        const ArkSandboxMode prev_sb = sandbox_mode_;
        next_sandbox = recompute_all_sandbox_policies_locked();
        if (next_sandbox != prev_sb) {
            sandbox_changed = true;
            sb_cb = sandbox_cb_;
        }
    }
    if (sandbox_changed) {
        if (b_.script_engine) b_.script_engine->set_sandbox_mode(next_sandbox);
        if (sb_cb) sb_cb(next_sandbox);
    }
}

void HotReloadManager::clear_mod_high_risk_edit(std::string_view mod_id) {
    if (mod_id.empty()) return;
    ArkSandboxMode next_sandbox = ARK_SANDBOX_STANDARD;
    bool sandbox_changed = false;
    SandboxChangedCallback sb_cb;
    {
        std::lock_guard lock(mutex_);
        if (high_risk_edit_mods_.erase(std::string(mod_id)) == 0) return;
        const ArkSandboxMode prev_sb = sandbox_mode_;
        next_sandbox = recompute_all_sandbox_policies_locked();
        if (next_sandbox != prev_sb) {
            sandbox_changed = true;
            sb_cb = sandbox_cb_;
        }
    }
    if (sandbox_changed) {
        if (b_.script_engine) b_.script_engine->set_sandbox_mode(next_sandbox);
        if (sb_cb) sb_cb(next_sandbox);
    }
}

ReloadSummary HotReloadManager::reset_safe_mode_and_reload() {
    const bool was_safe_mode = b_.crash_guard && b_.crash_guard->in_safe_mode();
    if (b_.crash_guard) {
        b_.crash_guard->exit_safe_mode();
    }
    ReloadSummary summary = reload_all_mods();
    if (was_safe_mode) {
        summary.safe_mode = true;
        summary.requires_restart = true;
        summary.safe_mode_exit_scheduled =
            b_.crash_guard && b_.crash_guard->safe_mode_exit_scheduled();
    }
    return summary;
}

std::vector<ModRuntimeState> HotReloadManager::list_mods() const {
    std::lock_guard lock(mutex_);
    return mods_;
}

ArkSandboxMode HotReloadManager::effective_sandbox_mode() const {
    std::lock_guard lock(mutex_);
    return sandbox_mode_;
}

bool HotReloadManager::in_safe_mode() const {
    return b_.crash_guard && b_.crash_guard->in_safe_mode();
}

} // namespace ark::runtime
