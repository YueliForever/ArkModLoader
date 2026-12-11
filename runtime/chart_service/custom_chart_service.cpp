#include "chart_service/custom_chart_service.hpp"

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <unordered_set>

#include "ark/core/fs_utf8.hpp"

namespace ark::runtime {

namespace {

constexpr const char* kChartServiceVfsModId = "__ark_custom_chart_catalog__";

std::string_view trim_ws(std::string_view s) {
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front()))) s.remove_prefix(1);
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) s.remove_suffix(1);
    return s;
}

bool is_safe_song_id(std::string_view id) {
    if (id.empty() || id.size() > 96) return false;
    for (char c : id) {
        if (!(std::isalnum(static_cast<unsigned char>(c)) || c == '_' || c == '-')) {
            return false;
        }
    }
    return true;
}

} // namespace

CustomChartService::CustomChartService(core::VirtualFileSystem& vfs,
                                       std::string cache_dir,
                                       core::ILogger* logger)
    : vfs_(vfs), cache_dir_(std::move(cache_dir)), logger_(logger) {}

bool CustomChartService::is_valid_json_object_snippet(std::string_view snippet) {
    snippet = trim_ws(snippet);
    if (snippet.size() < 2 || snippet.front() != '{' || snippet.back() != '}') return false;

    int depth = 0;
    bool in_str = false;
    bool escaped = false;
    for (size_t i = 0; i < snippet.size(); ++i) {
        char c = snippet[i];
        if (in_str) {
            if (escaped) {
                escaped = false;
            } else if (c == '\\') {
                escaped = true;
            } else if (c == '"') {
                in_str = false;
            }
            continue;
        }
        if (c == '"') {
            in_str = true;
        } else if (c == '{') {
            ++depth;
        } else if (c == '}') {
            --depth;
            if (depth < 0) return false;
            if (depth == 0 && i + 1 != snippet.size()) return false;
        }
    }
    return !in_str && depth == 0;
}

bool CustomChartService::register_chart(CustomChartEntry entry, std::string* out_error) {
    if (entry.owner_mod_id.empty()) {
        if (out_error) *out_error = "owner_mod_id is required";
        return false;
    }
    if (!is_safe_song_id(entry.song_id)) {
        if (out_error) *out_error = "Invalid song_id (must match [A-Za-z0-9_-]{1,96})";
        return false;
    }
    if (!is_valid_json_object_snippet(entry.song_json_object)) {
        if (out_error) *out_error = "song_json_object is not a balanced JSON object";
        return false;
    }
    if (!entry.pack_json_object.empty() && !is_valid_json_object_snippet(entry.pack_json_object)) {
        if (out_error) *out_error = "pack_json_object is not a balanced JSON object";
        return false;
    }

    std::lock_guard lock(mutex_);
    // Replace existing entry with same song_id if higher/equal priority
    for (auto& existing : entries_) {
        if (existing.song_id == entry.song_id) {
            if (entry.priority >= existing.priority) {
                existing = std::move(entry);
                return true;
            }
            if (out_error) *out_error = "Higher-priority custom chart already owns song_id";
            return false;
        }
    }
    entries_.push_back(std::move(entry));
    return true;
}

void CustomChartService::unregister_mod(std::string_view mod_id) {
    std::lock_guard lock(mutex_);
    entries_.erase(
        std::remove_if(entries_.begin(), entries_.end(),
                       [&](const CustomChartEntry& e) { return e.owner_mod_id == mod_id; }),
        entries_.end());
    if (entries_.empty()) {
        vfs_.unmount_mod(kChartServiceVfsModId);
    }
}

void CustomChartService::clear() {
    std::lock_guard lock(mutex_);
    entries_.clear();
    vfs_.unmount_mod(kChartServiceVfsModId);
}

size_t CustomChartService::chart_count() const {
    std::lock_guard lock(mutex_);
    return entries_.size();
}

std::vector<CustomChartEntry> CustomChartService::charts() const {
    std::lock_guard lock(mutex_);
    return entries_;
}

std::optional<std::string> CustomChartService::merge_into_json_array(
    std::string_view base_json,
    std::string_view array_key,
    const std::vector<std::string>& extra_objects,
    std::string* out_error) {
    if (extra_objects.empty()) {
        return std::string(base_json);
    }

    const std::string key_token = "\"" + std::string(array_key) + "\"";
    bool in_str = false;
    bool escaped = false;
    int obj_depth = 0;
    size_t array_open = std::string_view::npos;

    // Locate `"<array_key>" : [` at top-level object depth 1
    for (size_t i = 0; i < base_json.size(); ++i) {
        char c = base_json[i];
        if (in_str) {
            if (escaped) escaped = false;
            else if (c == '\\') escaped = true;
            else if (c == '"') in_str = false;
            continue;
        }
        if (c == '{') {
            ++obj_depth;
        } else if (c == '}') {
            --obj_depth;
        } else if (c == '"') {
            if (obj_depth == 1 && base_json.substr(i, key_token.size()) == key_token) {
                size_t p = i + key_token.size();
                while (p < base_json.size() && std::isspace(static_cast<unsigned char>(base_json[p]))) ++p;
                if (p < base_json.size() && base_json[p] == ':') {
                    ++p;
                    while (p < base_json.size() && std::isspace(static_cast<unsigned char>(base_json[p]))) ++p;
                    if (p < base_json.size() && base_json[p] == '[') {
                        array_open = p;
                        break;
                    }
                }
            }
            in_str = true;
        }
    }

    if (array_open == std::string_view::npos) {
        if (out_error) *out_error = "Could not locate top-level JSON array '" + std::string(array_key) + "'";
        return std::nullopt;
    }

    // Find matching closing `]` of that array and check whether array already has items
    int arr_depth = 0;
    bool has_existing_elements = false;
    in_str = false;
    escaped = false;
    size_t array_close = std::string_view::npos;

    for (size_t i = array_open; i < base_json.size(); ++i) {
        char c = base_json[i];
        if (in_str) {
            if (escaped) escaped = false;
            else if (c == '\\') escaped = true;
            else if (c == '"') in_str = false;
            continue;
        }
        if (c == '"') {
            in_str = true;
            if (arr_depth == 1) has_existing_elements = true;
        } else if (c == '[') {
            ++arr_depth;
        } else if (c == ']') {
            --arr_depth;
            if (arr_depth == 0) {
                array_close = i;
                break;
            }
        } else if (arr_depth == 1 && !std::isspace(static_cast<unsigned char>(c))) {
            has_existing_elements = true;
        }
    }

    if (array_close == std::string_view::npos) {
        if (out_error) *out_error = "Unterminated JSON array '" + std::string(array_key) + "'";
        return std::nullopt;
    }

    std::string out;
    out.reserve(base_json.size() + extra_objects.size() * 256);
    out.append(base_json.substr(0, array_close));
    for (size_t i = 0; i < extra_objects.size(); ++i) {
        if (has_existing_elements || i > 0) {
            out.append(",\n");
        }
        out.append(trim_ws(extra_objects[i]));
    }
    out.append(base_json.substr(array_close));
    return out;
}

CatalogMergeResult CustomChartService::materialize_and_mount(
    ArkSandboxMode sandbox_mode,
    std::string_view base_songlist_json,
    std::string_view base_packlist_json) {
    CatalogMergeResult res;
    if (sandbox_mode != ARK_SANDBOX_OFFLINE) {
        res.error = "CustomChartService requires ARK_SANDBOX_OFFLINE (Offline Sandbox Guard)";
        if (logger_) logger_->log(ARK_LOG_WARN, "CustomCharts", res.error);
        return res;
    }

    std::vector<CustomChartEntry> snapshot;
    {
        std::lock_guard lock(mutex_);
        snapshot = entries_;
    }

    if (snapshot.empty()) {
        res.ok = true;
        return res;
    }

    std::vector<std::string> extra_songs;
    std::vector<std::string> extra_packs;
    std::unordered_set<std::string> seen_packs;

    for (const auto& e : snapshot) {
        extra_songs.push_back(e.song_json_object);
        if (!e.pack_json_object.empty()) {
            const std::string key = e.pack_id.empty() ? e.pack_json_object : e.pack_id;
            if (seen_packs.insert(key).second) {
                extra_packs.push_back(e.pack_json_object);
            }
        }
    }

    std::string err;
    auto merged_songs = merge_into_json_array(base_songlist_json, "songs", extra_songs, &err);
    if (!merged_songs) {
        res.error = "Failed to merge songlist: " + err;
        return res;
    }

    std::optional<std::string> merged_packs;
    if (!extra_packs.empty() && !base_packlist_json.empty()) {
        merged_packs = merge_into_json_array(base_packlist_json, "packs", extra_packs, &err);
        if (!merged_packs) {
            res.error = "Failed to merge packlist: " + err;
            return res;
        }
    }

    namespace fs = std::filesystem;
    std::error_code ec;
    fs::path out_dir = core::path_from_utf8(cache_dir_) / "vfs_merged" / "songs";
    fs::create_directories(out_dir, ec);
    if (ec) {
        res.error = "Failed to create cache dir: " + ec.message();
        return res;
    }

    const fs::path songlist_path = out_dir / "songlist";
    {
        std::ofstream ofs(songlist_path, std::ios::binary | std::ios::trunc);
        if (!ofs) {
            res.error = "Failed to write merged songlist";
            return res;
        }
        ofs.write(merged_songs->data(), static_cast<std::streamsize>(merged_songs->size()));
    }

    vfs_.unmount_mod(kChartServiceVfsModId);
    const std::string songlist_utf8 = core::path_to_generic_utf8(songlist_path);
    vfs_.mount_file(kChartServiceVfsModId, 1000, "songs/songlist", songlist_utf8);
    res.merged_songlist_path = songlist_utf8;
    res.merged_songs = extra_songs.size();

    if (merged_packs) {
        const fs::path packlist_path = out_dir / "packlist";
        std::ofstream ofs(packlist_path, std::ios::binary | std::ios::trunc);
        if (!ofs) {
            res.error = "Failed to write merged packlist";
            return res;
        }
        ofs.write(merged_packs->data(), static_cast<std::streamsize>(merged_packs->size()));
        const std::string packlist_utf8 = core::path_to_generic_utf8(packlist_path);
        vfs_.mount_file(kChartServiceVfsModId, 1000, "songs/packlist", packlist_utf8);
        res.merged_packlist_path = packlist_utf8;
        res.merged_packs = extra_packs.size();
    }

    // Mount every custom song's chart/audio/jacket directory into songs/<song_id>/
    for (const auto& e : snapshot) {
        if (!e.chart_host_dir.empty()) {
            vfs_.mount_directory(kChartServiceVfsModId, e.priority, "songs/" + e.song_id, e.chart_host_dir);
        }
    }

    res.ok = true;
    if (logger_) {
        logger_->log(ARK_LOG_INFO, "CustomCharts",
                     "Materialized " + std::to_string(res.merged_songs) + " custom chart(s) and " +
                         std::to_string(res.merged_packs) + " custom pack(s) into VFS");
    }
    return res;
}

} // namespace ark::runtime
