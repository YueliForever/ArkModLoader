#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include "ark/core/hal.hpp"

namespace ark::core {

class RttiResolver;

struct BindingRelocationHint {
    std::string pattern;
    std::string rtti_name;
    size_t rtti_slot = 0;
    std::string rodata_anchor;
};

struct BindingSymbolEntry {
    uintptr_t rva = 0;
    std::array<uint8_t, 16> expected_bytes{};
    bool disabled = false;
    std::optional<BindingRelocationHint> relocation;
};

struct BindingCodePatchSite {
    std::string symbol;             /* Symbol key in `symbols` (provides RVA + 16-byte context check) */
    size_t word_offset = 0;         /* 4-byte-aligned byte offset relative to `symbol` RVA */
    uint32_t expected_word = 0;     /* Expected stock 32-bit instruction word */
    uint32_t replacement_word = 0;  /* Replacement 32-bit instruction word */
};

struct BindingCodePatchEntry {
    bool disabled = false;
    std::vector<BindingCodePatchSite> sites;
    bool safe_mode_required = false;
};

struct BindingNetworkEnvironment {
    std::string official_api_origin;
    std::string official_auth_origin;
    std::string official_api_path_prefix;
    std::vector<std::string> edition_tags;

    [[nodiscard]] bool empty() const noexcept {
        return official_api_origin.empty() && official_auth_origin.empty() &&
               official_api_path_prefix.empty() && edition_tags.empty();
    }
    [[nodiscard]] bool has_edition_tag(std::string_view tag) const noexcept;
};

/**
 * Runtime Binding Profile (Schemas v2 and v3/v3.1).
 *
 * Symbol RVAs, 16-byte prologues, key-addressed code-patch descriptors, and optional
 * version network metadata are selected by platform, architecture and Build-ID.
 * Layouts and platform names are recorded for migration and inspection.
 */
struct BindingProfile {
    uint32_t schema_version = 2;
    std::string profile_id;
    std::string platform;     /* e.g. "android-arm64", "ios-arm64" */
    std::string arch;         /* e.g. "arm64-v8a", "arm64" */
    std::string build_id;     /* Full hexadecimal ELF Build-ID / Mach-O LC_UUID */
    std::string game_version; /* Optional informational version string */
    std::optional<BindingNetworkEnvironment> network_environment;
    std::string source = "embedded"; /* "embedded", "external", "relocated", "unmatched" */

    std::unordered_map<std::string, BindingSymbolEntry> symbols;
    std::unordered_map<std::string, BindingCodePatchEntry> code_patches;
    std::unordered_map<std::string, size_t> vtable_slots;
    std::unordered_map<std::string, size_t> struct_offsets;
    std::unordered_map<std::string, uintptr_t> data_rvas;
    std::unordered_map<std::string, std::string> rtti_aliases;
    std::unordered_map<std::string, std::string> platform_symbols;
    std::unordered_map<std::string, size_t> class_vtable_lengths;
    std::unordered_map<std::string, std::string> field_type_signatures;
    std::unordered_map<std::string, std::string> aot_bridge_requirements;

    [[nodiscard]] bool matches_target(std::string_view target_platform,
                                      std::string_view target_arch,
                                      std::string_view target_build_id) const noexcept;

    [[nodiscard]] const BindingSymbolEntry* find_symbol(std::string_view name) const;
    [[nodiscard]] const BindingCodePatchEntry* find_code_patch(std::string_view key) const;
    [[nodiscard]] size_t vtable_slot(std::string_view key, size_t fallback) const;
    [[nodiscard]] size_t struct_offset(std::string_view key, size_t fallback) const;
    [[nodiscard]] uintptr_t data_rva(std::string_view key, uintptr_t fallback) const;
    [[nodiscard]] std::string_view rtti_name(std::string_view logical_key,
                                             std::string_view fallback) const;
    [[nodiscard]] std::string_view platform_symbol(std::string_view logical_key,
                                                   std::string_view fallback) const;

    [[nodiscard]] static std::optional<BindingProfile> parse_json(std::string_view json_text,
                                                                  std::string* out_error = nullptr);
    [[nodiscard]] std::string to_json(bool review_required = false) const;
};

struct ProfileLoadResult {
    std::shared_ptr<const BindingProfile> profile;
    bool exact_build_match = false;
    bool loaded_from_external = false;
    std::string loaded_path;
    std::string diagnostic;
};

/**
 * Policy-free provider of embedded binding profiles injected into `BindingProfileLoader`.
 * Keeps `ark_fabric` and `ark_loader` completely independent of game-specific profile bundles.
 */
class IProfileSource {
public:
    virtual ~IProfileSource() = default;
    [[nodiscard]] virtual const std::vector<BindingProfile>& embedded_profiles() const = 0;
    [[nodiscard]] virtual const BindingProfile* baseline_profile() const = 0;
    [[nodiscard]] virtual bool query_class_metadata(const BindingProfile&, std::string_view,
                                                    ArkBindingClassMetadata&) const {
        return false;
    }
};

using BundledProfileReader = std::function<std::vector<std::pair<std::string, std::string>>()>;

/**
 * Loads the active BindingProfile for a target `IBinaryImage` from external hot-update JSON
 * files (preferred), compile-time embedded profiles, or patch-time bundled auto-adapt profiles.
 * Unmatched Android ARM64 images can generate a draft in the profiles directory.
 */
class BindingProfileLoader {
public:
    /**
     * Stack-safe RAII registration guard for the fallback default `IProfileSource`.
     * Supports arbitrary LIFO nested restoration and FIFO out-of-order teardown, and allows
     * binding `nullptr` to explicitly shadow an outer default source in isolated tests.
     */
    class ScopedSourceGuard {
    public:
        ScopedSourceGuard() noexcept = default;
        explicit ScopedSourceGuard(const IProfileSource* source) noexcept;
        ~ScopedSourceGuard();

        ScopedSourceGuard(const ScopedSourceGuard&) = delete;
        ScopedSourceGuard& operator=(const ScopedSourceGuard&) = delete;
        ScopedSourceGuard(ScopedSourceGuard&& other) noexcept;
        ScopedSourceGuard& operator=(ScopedSourceGuard&& other) noexcept;

        void bind(const IProfileSource* source) noexcept;
        void reset() noexcept;
        [[nodiscard]] bool active() const noexcept { return linked_; }

    private:
        const IProfileSource* source_ = nullptr;
        ScopedSourceGuard* prev_ = nullptr;
        ScopedSourceGuard* next_ = nullptr;
        bool linked_ = false;
    };

    [[nodiscard]] static const IProfileSource* default_source() noexcept;

    [[nodiscard]] static const std::vector<BindingProfile>& load_embedded_profiles(
        const IProfileSource* source = nullptr);
    [[nodiscard]] static const BindingProfile* baseline_profile(
        const IProfileSource* source = nullptr);
    [[nodiscard]] static bool has_verified_profile(const BindingProfile* profile,
                                                   std::string_view build_id,
                                                   const IProfileSource* source = nullptr) noexcept;

    static ProfileLoadResult load_for_image(const IBinaryImage& image,
                                            std::string_view platform,
                                            std::string_view arch,
                                            std::string_view profiles_dir = {},
                                            ILogger* logger = nullptr,
                                            const RttiResolver* rtti = nullptr,
                                            const IProfileSource* source = nullptr,
                                            std::string_view bundled_profiles_dir = {},
                                            const BundledProfileReader& bundled_profile_reader = {});

    static ProfileLoadResult load_for_target(std::string_view platform,
                                             std::string_view arch,
                                             std::string_view build_id,
                                             std::string_view profiles_dir = {},
                                             ILogger* logger = nullptr,
                                             const IProfileSource* source = nullptr,
                                             std::string_view bundled_profiles_dir = {},
                                             const BundledProfileReader& bundled_profile_reader = {});
};

} // namespace ark::core
