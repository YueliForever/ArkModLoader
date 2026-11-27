#pragma once

#include <cstdint>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "ark/core/hal.hpp"
#include "ark/core/vfs.hpp"
#include "chart_service/custom_chart_port.hpp"

namespace ark::runtime {

/**
 * Multi-mod Custom Chart Catalog Service (strictly isolated under ARK_SANDBOX_OFFLINE).
 */
class CustomChartService : public ICustomChartPort {
public:
    CustomChartService(core::VirtualFileSystem& vfs,
                       std::string cache_dir,
                       core::ILogger* logger = nullptr);
    ~CustomChartService() override = default;

    bool register_chart(CustomChartEntry entry, std::string* out_error = nullptr) override;
    void unregister_mod(std::string_view mod_id) override;
    void clear() override;

    [[nodiscard]] size_t chart_count() const override;
    [[nodiscard]] std::vector<CustomChartEntry> charts() const override;

    [[nodiscard]] static std::optional<std::string> merge_into_json_array(
        std::string_view base_json,
        std::string_view array_key,
        const std::vector<std::string>& extra_objects,
        std::string* out_error = nullptr);

    CatalogMergeResult materialize_and_mount(
        ArkSandboxMode sandbox_mode,
        std::string_view base_songlist_json,
        std::string_view base_packlist_json);

private:
    static bool is_valid_json_object_snippet(std::string_view snippet);

    core::VirtualFileSystem& vfs_;
    std::string cache_dir_;
    core::ILogger* logger_ = nullptr;
    mutable std::mutex mutex_;
    std::vector<CustomChartEntry> entries_;
};

} // namespace ark::runtime
