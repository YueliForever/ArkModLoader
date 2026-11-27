#pragma once

namespace ark::runtime {

/**
 * Minimal gameplay activity query exposed via `ServiceLocator` so lower-layer
 * modules (e.g., `audio`) can gate live-gameplay mutations without depending on
 * `gameplay_service`.
 */
class IGameplayActiveProbe {
public:
    virtual ~IGameplayActiveProbe() = default;
    [[nodiscard]] virtual bool is_gameplay_active() const noexcept = 0;
};

} // namespace ark::runtime
