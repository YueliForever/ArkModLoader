#include "hot_reload_internal.hpp"

#include <algorithm>
#include <cctype>
#include <fstream>
#include <thread>
#include <unordered_set>

#include "ark/core/fs_utf8.hpp"
#include "data/zip_archive.hpp"

namespace ark::runtime {

namespace fs = std::filesystem;
using namespace hot_reload_detail;

namespace {

bool has_zip_extension(const fs::path& p) {
    std::string ext = core::path_to_utf8(p.extension());
    std::transform(ext.begin(), ext.end(), ext.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return ext == ".zip";
}

bool has_archive_extension(const fs::path& p) {
    return has_zip_extension(p) || data::AmodPackageVerifier::has_amod_extension(p);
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

} // namespace

bool HotReloadManager::import_mod(std::string_view source_dir, std::string* out_error) {
    LifecycleGate gate(*this, LifecycleOp::Install, out_error);
    if (!gate) return false;
    auto result = import_directory_gated(source_dir, {});
    if (out_error) *out_error = result.error.empty() && result.requires_restart
        ? "Package staged. Restart required" : result.error;
    return result.ok || (result.files_committed && result.requires_restart && result.error.empty());
}

ArchiveImportResult HotReloadManager::import_directory_gated(std::string_view source_dir, const AsyncRequest& request) {
    ArchiveImportResult result;
    result.stage = "validation";
    if (source_dir.empty() || b_.mods_root_dir.empty()) {
        result.error = "Invalid import source or mods directory";
        return result;
    }

    const fs::path src = core::path_from_utf8(source_dir);
    std::error_code ec;
    if (!fs::is_directory(src, ec)) {
        result.error = "Import path is not a directory";
        return result;
    }

    const fs::path manifest_path = src / "mod.json";
    if (!fs::is_regular_file(manifest_path, ec)) {
        result.error = "Missing mod.json in import directory";
        return result;
    }

    std::ifstream ifs(manifest_path, std::ios::binary);
    std::string json((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
    std::string parse_err;
    auto parsed = ModScanner::parse_manifest_json(json, core::path_to_generic_utf8(src), &parse_err);
    if (!parsed) {
        result.error = "Invalid mod.json: " + parse_err;
        return result;
    }
    const std::string& mod_id = parsed->manifest.id;
    if (!is_safe_mod_folder_name(mod_id)) {
        result.error = "Unsafe mod id for installation: " + mod_id;
        return result;
    }

    static_cast<SingleReloadResult&>(result) = install_mod_batch({InstallSource{mod_id, src}}, {}, "directory", request);
    if (result.files_committed) {
        result.imported_count = 1;
        result.imported_ids.push_back(mod_id);
    }
    return result;
}

ArchiveImportResult HotReloadManager::import_mod_archive(std::string_view zip_path,
                                                         std::string_view display_name) {
    ArchiveImportResult result{};
    LifecycleGate gate(*this, LifecycleOp::Install, &result.error);
    if (!gate) return result;
    return import_archive_gated(zip_path, display_name, {});
}

ArchiveImportResult HotReloadManager::import_archive_gated(std::string_view zip_path,
    std::string_view display_name, const AsyncRequest& request, std::optional<bool> profile) {
    ArchiveImportResult result;
    result.stage = "validation";
    if (zip_path.empty() || b_.mods_root_dir.empty()) {
        result.error = "Invalid archive path or mods directory";
        return result;
    }

    std::error_code ec;
    const fs::path src_zip = core::path_from_utf8(zip_path);
    if (!fs::is_regular_file(src_zip, ec)) {
        result.error = "Archive file does not exist";
        return result;
    }

    const fs::path stage_parent = !b_.import_dir.empty() ? core::path_from_utf8(b_.import_dir)
                                                         : core::path_from_utf8(b_.mods_root_dir);
    fs::create_directories(stage_parent, ec);
    const uint64_t seq = next_archive_stage_seq();
    const fs::path stage_root = stage_parent / (".ark_zip_stage_" + std::to_string(seq));
    ScopedDirCleanup cleanup{stage_root};

    const fs::path outer_dir = stage_root / "outer";
    std::string source = "zip";
    std::string attested_pkg_json;
    std::string attested_sig_json;
    if (data::AmodPackageVerifier::has_amod_extension(src_zip)) {
        std::vector<AmodTrustedPublisher> pubs_copy;
        {
            std::lock_guard lock(mutex_);
            pubs_copy = trusted_publishers_;
        }
        const auto store = build_trust_store(pubs_copy, effective_base_files_dir(), result.error);
        if (!store) return result;
        data::AmodVerifyOptions vopts;
        vopts.loader_api_version = b_.loader_api_version;
        vopts.require_trusted_signature = b_.require_trusted_amod_signatures;
        vopts.extract_payload = true;
        const auto vres = data::AmodPackageVerifier::verify_package(src_zip, outer_dir, &*store, vopts);
        if (!vres.ok) {
            result.error = vres.error.empty() ? "Signed .amod verification failed" : vres.error;
            return result;
        }
        // Automatically route signed `package_type: "profile"` .amod packages into profiles_dir.
        if (profile && *profile != (vres.metadata.package_type == data::AmodPackageType::Profile)) {
            result.error = "Package type does not match the requested update layer";
            return result;
        }
        if (vres.metadata.package_type == data::AmodPackageType::Profile) {
            if (stopping_ || (request && request.phase() != RequestPhase::Committed && !request.commit())) {
                result.error = "Profile import cancelled";
                return result;
            }
            const auto pres = install_profile_gated(zip_path);
            if (!pres.ok) {
                result.error = pres.error;
                return result;
            }
            result.stage = "restart";
            result.files_committed = true;
            result.imported_count = 1;
            result.requires_restart = true;
            result.installed_profile_id = pres.profile_id;
            result.installed_profile_path = pres.installed_path;
            result.imported_ids.push_back(pres.profile_id);
            return result;
        }
        source = vres.signed_by_trusted_key ? "signed:" + vres.key_id : "amod";
        if (vres.contains_native_binary && vres.signed_by_trusted_key) {
            attested_pkg_json = vres.raw_package_json;
            attested_sig_json = vres.raw_signature_json;
        }
    } else {
        if (profile.value_or(false)) {
            result.error = "Expected a profile package";
            return result;
        }
        const auto outer_res = SecureZipExtractor::extract(core::path_to_utf8(src_zip), core::path_to_utf8(outer_dir));
        if (!outer_res.ok) {
            result.error = outer_res.error.empty() ? "Failed to extract ZIP archive" : outer_res.error;
            return result;
        }
    }

    uint32_t cumulative_files = 0;
    uint64_t cumulative_bytes = 0;
    constexpr size_t kMaxNestedZips = 16;
    constexpr uint32_t kMaxTotalExtractedFiles = 8192u;
    constexpr uint64_t kMaxTotalExtractedBytes = 256ull * 1024ull * 1024ull;
    {
        // Account outer archive extraction toward aggregate nested budget.
        std::error_code c_ec;
        for (auto it = fs::recursive_directory_iterator(outer_dir, fs::directory_options::none, c_ec);
             !c_ec && it != fs::recursive_directory_iterator(); it.increment(c_ec)) {
            std::error_code s_ec;
            if (it->is_regular_file(s_ec)) {
                ++cumulative_files;
                cumulative_bytes += fs::file_size(it->path(), s_ec);
            }
        }
    }

    std::vector<InstallSource> discovered;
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
        auto parsed = ModScanner::parse_manifest_json(json, core::path_to_generic_utf8(mod_dir), &parse_err);
        if (!parsed) {
            if (first_err.empty()) first_err = "Invalid mod.json: " + parse_err;
            return false;
        }
        const std::string& mod_id = parsed->manifest.id;
        if (!is_safe_mod_folder_name(mod_id)) {
            if (first_err.empty()) first_err = "Unsafe mod id: " + mod_id;
            return false;
        }
        if (!seen_ids.insert(mod_id).second) {
            if (first_err.empty()) first_err = "Duplicate mod id: " + mod_id;
            return false;
        }
        {
            discovered.push_back(InstallSource{mod_id, mod_dir});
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
            const std::string fname = core::path_to_utf8(entry.path().filename());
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
                if (nested_zip_count >= kMaxNestedZips) {
                    if (first_err.empty()) {
                        first_err = "Nested ZIP count limit exceeded (max 16)";
                    }
                    break;
                }
                if (cumulative_files >= kMaxTotalExtractedFiles || cumulative_bytes >= kMaxTotalExtractedBytes) {
                    if (first_err.empty()) {
                        first_err = "Nested ZIP aggregate file/byte budget exceeded";
                    }
                    break;
                }
                ++nested_zip_count;
                const fs::path inner_dir = stage_root / ("inner_" + std::to_string(++nested_extract_seq));
                ZipExtractOptions inner_opts{};
                inner_opts.max_entries = kMaxTotalExtractedFiles - cumulative_files;
                inner_opts.max_total_bytes = kMaxTotalExtractedBytes - cumulative_bytes;
                const auto inner_res = SecureZipExtractor::extract(
                    core::path_to_utf8(zf), core::path_to_utf8(inner_dir), inner_opts);
                if (!inner_res.ok) {
                    if (first_err.empty()) {
                        first_err = "Nested ZIP error (" + core::path_to_utf8(zf.filename()) + "): " + inner_res.error;
                    }
                    continue;
                }
                cumulative_files += inner_res.file_count;
                cumulative_bytes += inner_res.total_bytes;
                self(self, inner_dir, 0, zip_depth + 1);
            }
        }
    };

    collect_from_dir(collect_from_dir, outer_dir, 0, 0);

    if (discovered.empty() || !first_err.empty()) {
        result.error = first_err.empty() ? "No valid mod.json found in ZIP archive" : first_err;
        return result;
    }

    // Nested and multi-Mod archives install into a common group directory.
    std::string group;
    if (discovered.size() > 1 || nested_zip_count > 0) {
        const auto requested = core::path_to_utf8(core::path_from_utf8(display_name).stem());
        group = sanitize_group_folder_name(requested.empty() ? core::path_to_utf8(src_zip.stem()) : requested);
    }
    static_cast<SingleReloadResult&>(result) = install_mod_batch(discovered, group, std::move(source), request,
        std::move(attested_pkg_json), std::move(attested_sig_json));
    if (!result.files_committed) return result;
    result.target_subdir = std::move(group);
    for (const auto& mod : discovered) result.imported_ids.push_back(mod.id);
    result.imported_count = result.imported_ids.size();
    if (b_.logger) {
        b_.logger->log(ARK_LOG_INFO, "HotReload",
                       "Imported " + std::to_string(result.imported_count) + " mod(s) from archive '" +
                           core::path_to_utf8(src_zip.filename()) + "'" +
                           (result.target_subdir.empty() ? " into mods/" : (" into mods/" + result.target_subdir + "/")));
    }
    return result;
}

template<typename Job>
AsyncRequest HotReloadManager::submit_install(Job job, AsyncRequest::Listener observer, std::string& error) {
    auto self = weak_from_this().lock();
    auto activity = std::make_shared<MainThreadDispatcher::Activity>(b_.main_thread);
    if (!self || !b_.main_thread || !activity->accepting()) {
        error = "Package dispatcher unavailable";
        return {};
    }
    auto gate = std::make_shared<LifecycleGate>(*this, LifecycleOp::Install, &error);
    if (!*gate) return {};
    auto ticket = b_.main_thread->accept_request({}, "packages", std::chrono::minutes(5));
    if (!ticket || (observer && !ticket.subscribe(std::move(observer)))) {
        if (ticket) (void)ticket.cancel();
        error = "Cannot reserve package completion";
        return {};
    }
    try {
        std::thread([activity, self, gate = std::move(gate), ticket, job = std::move(job)]() mutable {
            decltype(job(*self, ticket)) result;
            try {
                result = job(*self, ticket);
            } catch (const std::exception& ex) {
                result.error = ex.what();
                result.unconfirmed = ticket.phase() == RequestPhase::Committed;
            } catch (...) {
                result.error = "Unexpected non-standard exception during package install";
                result.unconfirmed = ticket.phase() == RequestPhase::Committed;
            }
            gate.reset();
            const auto phase = result.unconfirmed ? RequestPhase::Unconfirmed :
                result.error.empty() ? RequestPhase::Succeeded : RequestPhase::Failed;
            const auto message = result.error;
            ticket.finish(phase, message, std::move(result));
        }).detach();
    } catch (const std::system_error& ex) {
        ticket.finish(RequestPhase::Failed, ex.what());
    }
    return ticket;
}

AsyncRequest HotReloadManager::submit_import(std::string path, AsyncRequest::Listener observer, std::string& error,
                                              std::string display, std::optional<bool> profile) {
    return submit_install([path = std::move(path), display = std::move(display), profile]
                          (HotReloadManager& self, const AsyncRequest& ticket) {
        return path.empty() ? self.import_inbox(ticket) : self.import_archive_gated(path, display, ticket, profile);
    }, std::move(observer), error);
}

AsyncRequest HotReloadManager::submit_handoff(std::string staged_path, AsyncRequest::Listener observer,
                                              std::string& error) {
    if (!b_.platform.starts_with("ios")) return submit_import({}, std::move(observer), error);
    const auto path = core::path_from_utf8(staged_path);
    const auto inbox = core::path_from_utf8(b_.import_dir);
    const auto claim = path.parent_path();
    std::error_code ec;
    if (inbox.empty() || claim.parent_path() != inbox ||
        !core::path_to_utf8(claim.filename()).starts_with(".ark_handoff_") ||
        !fs::is_directory(fs::symlink_status(claim, ec)) ||
        !has_archive_extension(path) || !fs::is_regular_file(fs::symlink_status(path, ec))) {
        error = "Invalid or missing staged archive";
        return {};
    }
    // Release exactly the Open-In copy on every exit, including a busy gate,
    // cancellation and exceptions. Never drain or delete the manual inbox.
    struct HandoffCopy {
        HandoffCopy(fs::path path, core::ILogger* log) : file(std::move(path)), logger(log) {}
        fs::path file;
        core::ILogger* logger;
        ~HandoffCopy() {
            std::error_code error;
            fs::remove(file, error);
            if (!error) fs::remove(file.parent_path(), error); // Only if empty.
            if (error && logger) logger->log(ARK_LOG_WARN, "FileHandoff",
                "Temporary archive cleanup deferred: " + error.message());
        }
    };
    auto copy = std::make_shared<HandoffCopy>(path, b_.logger);
    return submit_install([copy = std::move(copy)](HotReloadManager& self, const AsyncRequest& ticket) mutable {
        auto result = self.import_archive_gated(core::path_to_generic_utf8(copy->file), {}, ticket);
        copy.reset();
        return result;
    }, std::move(observer), error);
}

AsyncRequest HotReloadManager::submit_sync(std::string id, core::json::JsonArray changes, std::string& error) {
    return submit_install([id = std::move(id), changes = std::move(changes)]
                          (HotReloadManager& self, const AsyncRequest& ticket) {
        return DevSyncResult{self.sync_gated(id, changes, ticket), id};
    }, {}, error);
}

size_t HotReloadManager::import_pending_mods(std::string* out_error) {
    LifecycleGate gate(*this, LifecycleOp::Install, out_error);
    if (!gate) return 0;
    const auto result = import_inbox({});
    if (out_error) *out_error = result.error.empty() && result.requires_restart ? "Installed. Restart required" : result.error;
    return result.imported_count;
}

ArchiveImportResult HotReloadManager::import_inbox(const AsyncRequest& request) {
    ArchiveImportResult batch;
    batch.stage = "inbox";
    const auto inbox = core::path_from_utf8(b_.import_dir);
    std::error_code ec;
    std::vector<fs::path> entries;
    for (auto it = fs::directory_iterator(inbox, ec); !ec && it != fs::directory_iterator(); it.increment(ec)) {
        const auto& path = it->path();
        if (core::path_to_utf8(path.filename()).starts_with('.') || it->is_symlink()) continue;
        if (it->is_directory() || (it->is_regular_file() && has_archive_extension(path))) entries.push_back(path);
    }
    if (ec || entries.empty()) {
        batch.error = ec ? ec.message() : "No valid mods found in import folder";
        return batch;
    }
    std::sort(entries.begin(), entries.end());
    for (const auto& path : entries) {
        if (stopping_ || (request && request.terminal())) {
            batch.error += "Inbox processing interrupted";
            break;
        }
        // Claim before submission. After an interruption the hidden source is
        // retained for inspection, never silently submitted a second time.
        const auto claim = inbox / (".ark_claim_" + std::to_string(next_archive_stage_seq()));
        if (!fs::create_directory(claim, ec)) {
            batch.error = "Cannot reserve inbox source: " + ec.message();
            break;
        }
        const auto file = claim / path.filename();
        fs::rename(path, file, ec);
        if (ec) {
            batch.error = "Cannot claim inbox file: " + ec.message();
            break;
        }
        const auto name = core::path_to_generic_utf8(file);
        const auto part = fs::is_directory(file) ? import_directory_gated(name, request)
                                                 : import_archive_gated(name, {}, request);
        batch.imported_count += part.imported_count;
        batch.imported_ids.insert(batch.imported_ids.end(), part.imported_ids.begin(), part.imported_ids.end());
        if (part.files_committed)
            batch.configuration_saved = (!batch.files_committed || batch.configuration_saved) && part.configuration_saved;
        batch.files_committed |= part.files_committed;
        if (part.unconfirmed || (batch.error.empty() && (!part.error.empty() || batch.stage != "consent")))
            batch.stage = part.stage;
        batch.requires_restart |= part.requires_restart;
        batch.unconfirmed |= part.unconfirmed;
        if (!part.error.empty())
            batch.error += core::path_to_utf8(path.filename()) + " [" + part.stage + "]: " + part.error + "\n";
        if (part.files_committed) fs::remove_all(claim, ec);
        else if (!part.unconfirmed && !fs::exists(path)) {
            fs::rename(file, path, ec);
            if (!ec) fs::remove(claim, ec);
        }
        if (ec || part.unconfirmed) {
            if (ec) batch.error += "Inbox source retained: " + ec.message();
            break;
        }
    }
    if (batch.error.empty() && batch.requires_restart) batch.stage = "restart";
    batch.ok = batch.files_committed && batch.error.empty() && !batch.requires_restart && !batch.unconfirmed;
    return batch;
}

} // namespace ark::runtime
