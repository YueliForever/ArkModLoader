#include "host/registry_port.hpp"

namespace ark::runtime {

std::string_view access_tier_name(AccessTier tier) noexcept {
    switch (tier) {
        case AccessTier::Standard: return "standard";
        case AccessTier::OfflineNotSaved: return "offline";
        case AccessTier::CapabilityGated: return "capability";
    }
    return "standard";
}

std::optional<AccessTier> parse_access_tier(std::string_view name) noexcept {
    if (name == "standard" || name == "Standard") return AccessTier::Standard;
    if (name == "offline" || name == "offline_not_saved" || name == "OfflineNotSaved") {
        return AccessTier::OfflineNotSaved;
    }
    if (name == "capability" || name == "capability_gated" || name == "CapabilityGated") {
        return AccessTier::CapabilityGated;
    }
    return std::nullopt;
}

bool is_valid_registry_local_name(std::string_view local_name) noexcept {
    if (local_name.empty() || local_name.size() > 96) return false;
    for (unsigned char c : local_name) {
        const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                        (c >= '0' && c <= '9') || c == '_' || c == '-' || c == '.';
        if (!ok) return false;
    }
    return true;
}

std::optional<std::string> qualify_registry_id(std::string_view owner_mod_id,
                                               std::string_view name_or_qualified,
                                               bool allow_builtin_ns,
                                               std::string* out_error) {
    if (owner_mod_id.empty()) {
        if (out_error) *out_error = "owner mod_id must not be empty";
        return std::nullopt;
    }
    if (name_or_qualified.empty()) {
        if (out_error) *out_error = "descriptor local_name must not be empty";
        return std::nullopt;
    }

    const size_t colon = name_or_qualified.find(':');
    if (colon != std::string_view::npos) {
        const std::string_view ns = name_or_qualified.substr(0, colon);
        const std::string_view local = name_or_qualified.substr(colon + 1);
        if (ns == kBuiltinRegistryNamespace && !allow_builtin_ns) {
            if (out_error) *out_error = "namespace 'ark:' is reserved for built-in descriptors";
            return std::nullopt;
        }
        if (ns != owner_mod_id) {
            if (out_error) {
                *out_error = "descriptor namespace '" + std::string(ns) +
                             "' does not match owning mod '" + std::string(owner_mod_id) + "'";
            }
            return std::nullopt;
        }
        if (!is_valid_registry_local_name(local)) {
            if (out_error) *out_error = "invalid local_name in qualified descriptor id";
            return std::nullopt;
        }
        return std::string(ns) + ":" + std::string(local);
    }

    if (owner_mod_id == kBuiltinRegistryNamespace && !allow_builtin_ns) {
        if (out_error) *out_error = "namespace 'ark:' is reserved for built-in descriptors";
        return std::nullopt;
    }
    if (!is_valid_registry_local_name(name_or_qualified)) {
        if (out_error) *out_error = "invalid descriptor local_name (allowed: A-Z, a-z, 0-9, '_', '-', '.')";
        return std::nullopt;
    }
    return std::string(owner_mod_id) + ":" + std::string(name_or_qualified);
}

} // namespace ark::runtime
