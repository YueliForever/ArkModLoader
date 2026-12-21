#pragma once

#include <cstddef>
#include <string>
#include <string_view>

#include "ark/core/json.hpp"

namespace ark::runtime {

/**
 * Narrow pure-virtual port for the A15 unified global read-only diagnostic view.
 *
 * Aggregates authoritative state across A01-A14 without shadow caches or duplicated state,
 * enforcing strict capacity bounds and central sensitive-field redaction.
 */
class IHostDiagnosticsPort {
public:
    static constexpr std::string_view kPortName = "IHostDiagnosticsPort";
    static constexpr size_t kMaxJsonBytes = 65536u;

    virtual ~IHostDiagnosticsPort() = default;

    [[nodiscard]] virtual core::json::JsonVal collect_snapshot(bool shareable_redacted = false) const = 0;
    [[nodiscard]] virtual std::string collect_snapshot_json(bool shareable_redacted = false) const = 0;
};

} // namespace ark::runtime
