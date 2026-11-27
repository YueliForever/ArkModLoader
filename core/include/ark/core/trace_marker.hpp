#pragma once

#include <cstddef>
#include <string_view>

namespace ark::core {

/**
 * Platform-neutral trace section sink for frame-hot profiling (e.g. Android ATrace / Perfetto).
 *
 * Implementations must be thread-safe and lock-free on `is_enabled()` because
 * `ScopedTraceSection` probes the active sink on every frame-hot boundary.
 */
class ITraceSink {
public:
    virtual ~ITraceSink() = default;

    [[nodiscard]] virtual bool is_enabled() const noexcept = 0;
    virtual void begin_section(const char* name) noexcept = 0;
    virtual void end_section() noexcept = 0;
};

/**
 * Global wait-free trace sink registry.
 *
 * When no sink is installed (or the installed sink reports `is_enabled() == false`),
 * `ScopedTraceSection` incurs only a single atomic pointer load and performs zero
 * string formatting or heap allocation.
 */
class TraceMarker {
public:
    static void set_sink(ITraceSink* sink) noexcept;
    [[nodiscard]] static ITraceSink* sink() noexcept;
    [[nodiscard]] static bool is_enabled() noexcept;

    static void begin_section(const char* name) noexcept;
    static void end_section() noexcept;

    /**
     * RAII helper that installs a trace sink for the current scope and restores
     * the previous sink on destruction (useful for deterministic unit tests).
     */
    class ScopedSinkGuard {
    public:
        explicit ScopedSinkGuard(ITraceSink* sink) noexcept;
        ~ScopedSinkGuard() noexcept;

        ScopedSinkGuard(const ScopedSinkGuard&) = delete;
        ScopedSinkGuard& operator=(const ScopedSinkGuard&) = delete;

    private:
        ITraceSink* prev_ = nullptr;
    };
};

/**
 * Zero-allocation RAII trace section guard.
 *
 * Formats `<prefix>:<detail>` into a fixed stack buffer only when tracing is actively
 * enabled, guaranteeing zero overhead on normal frame-hot execution paths.
 */
class ScopedTraceSection {
public:
    static constexpr size_t kMaxLabelBytes = 96;

    explicit ScopedTraceSection(const char* name) noexcept;
    ScopedTraceSection(std::string_view prefix, std::string_view detail) noexcept;
    ~ScopedTraceSection() noexcept;

    ScopedTraceSection(const ScopedTraceSection&) = delete;
    ScopedTraceSection& operator=(const ScopedTraceSection&) = delete;

    [[nodiscard]] bool active() const noexcept { return active_sink_ != nullptr; }

private:
    ITraceSink* active_sink_ = nullptr;
};

} // namespace ark::core
