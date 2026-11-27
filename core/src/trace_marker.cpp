#include "ark/core/trace_marker.hpp"

#include <algorithm>
#include <atomic>
#include <cstring>

namespace ark::core {

namespace {

std::atomic<ITraceSink*> g_trace_sink{nullptr};

} // namespace

void TraceMarker::set_sink(ITraceSink* sink) noexcept {
    g_trace_sink.store(sink, std::memory_order_release);
}

ITraceSink* TraceMarker::sink() noexcept {
    return g_trace_sink.load(std::memory_order_acquire);
}

bool TraceMarker::is_enabled() noexcept {
    auto* s = g_trace_sink.load(std::memory_order_acquire);
    return s != nullptr && s->is_enabled();
}

void TraceMarker::begin_section(const char* name) noexcept {
    if (!name || !name[0]) return;
    auto* s = g_trace_sink.load(std::memory_order_acquire);
    if (s && s->is_enabled()) {
        s->begin_section(name);
    }
}

void TraceMarker::end_section() noexcept {
    auto* s = g_trace_sink.load(std::memory_order_acquire);
    if (s && s->is_enabled()) {
        s->end_section();
    }
}

TraceMarker::ScopedSinkGuard::ScopedSinkGuard(ITraceSink* sink) noexcept
    : prev_(g_trace_sink.exchange(sink, std::memory_order_acq_rel)) {}

TraceMarker::ScopedSinkGuard::~ScopedSinkGuard() noexcept {
    g_trace_sink.store(prev_, std::memory_order_release);
}

ScopedTraceSection::ScopedTraceSection(const char* name) noexcept {
    auto* s = g_trace_sink.load(std::memory_order_acquire);
    if (!s || !s->is_enabled() || !name || !name[0]) {
        return;
    }
    s->begin_section(name);
    active_sink_ = s;
}

ScopedTraceSection::ScopedTraceSection(std::string_view prefix, std::string_view detail) noexcept {
    auto* s = g_trace_sink.load(std::memory_order_acquire);
    if (!s || !s->is_enabled()) {
        return;
    }
    char buf[kMaxLabelBytes];
    size_t pos = 0;
    const size_t cap = kMaxLabelBytes - 1;

    if (!prefix.empty()) {
        const size_t n = std::min(prefix.size(), cap);
        std::memcpy(buf + pos, prefix.data(), n);
        pos += n;
    }
    if (!detail.empty() && pos < cap) {
        if (pos > 0 && pos + 1 < cap) {
            buf[pos++] = ':';
        }
        const size_t n = std::min(detail.size(), cap - pos);
        std::memcpy(buf + pos, detail.data(), n);
        pos += n;
    }
    if (pos == 0) {
        return;
    }
    buf[pos] = '\0';
    s->begin_section(buf);
    active_sink_ = s;
}

ScopedTraceSection::~ScopedTraceSection() noexcept {
    if (active_sink_) {
        active_sink_->end_section();
    }
}

} // namespace ark::core
