#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_set>
#include <variant>
#include <vector>

#include "ark/core/result.hpp"
#include "data/amod_package.hpp"
#include "mod_discovery/hot_reload_manager.hpp"
#include "mod_discovery/reload_plan.hpp"

namespace ark::runtime::hot_reload_detail {

using PersistenceResult = core::Result<std::monostate>;

bool is_reserved_system_mod_id(std::string_view id) noexcept;
uint64_t next_archive_stage_seq() noexcept;
std::optional<data::AmodTrustStore> build_trust_store(const std::vector<AmodTrustedPublisher>& pubs,
                                                      std::string_view base_dir,
                                                      std::string& error);
bool is_strictly_inside_root(const std::filesystem::path& target_canon,
                             const std::filesystem::path& root_canon);
void prune_empty_ancestors(std::filesystem::path dir, const std::filesystem::path& root_canon);
bool paths_refer_to_same_dir(const std::filesystem::path& a, const std::filesystem::path& b);
PersistenceResult io_failure(std::string message);
std::string format_utc_stamp_compact();
std::string format_utc_iso8601();

struct ScopedDirCleanup {
    std::filesystem::path dir;
    ~ScopedDirCleanup() {
        if (!dir.empty()) {
            std::error_code ec;
            std::filesystem::remove_all(dir, ec);
        }
    }
};

} // namespace ark::runtime::hot_reload_detail

namespace ark::runtime {

struct HotReloadManager::ChangePlan {
    std::vector<std::string> targets;
    std::unordered_set<std::string> pending_consent;
    hot_reload_detail::ReloadCandidates candidates;
    hot_reload_detail::ReloadPlan reload;
    std::vector<ModRuntimeState> states;
    bool safe = false;
    bool retiring = false;
    bool restoring = false;
    bool committed = false;
    uint64_t capabilities = 0;
};

} // namespace ark::runtime
