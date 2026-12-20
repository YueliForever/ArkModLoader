#pragma once

#include <utility>

#include "chart_service/live_catalog_service.hpp"
#include "game/catalog_tree_adapter.hpp"

namespace ark::runtime {

struct LiveCatalogService::RetiredIndices {
    bindings::CatalogSongIndexBundle indices{};
    uint64_t approx_bytes = 0;
    uint64_t retired_at_revision = 0;
    uint64_t retired_at_frame = 0;
    bool has_native_trees = false;
    /* Deliberately never invokes native destructors during process teardown */
};

namespace live_catalog_detail {

inline constexpr size_t kMaxSessionSongs = 16384;

// GL-only aggregation. A single import can span multiple frame budgets or
// lose members to a collision or removal before the native index is ready.
struct Materialization {
    Materialization(MainThreadDispatcher& dispatcher, std::string_view owner, std::string_view domain)
        : request(dispatcher.accept_request(owner, domain, std::chrono::minutes(10))) {}

    AsyncRequest request;
    size_t remaining = 0;
    BatchCatalogResult applied;

    void resolve(std::string_view id, std::string_view error = {}) {
        if (!remaining || request.terminal()) return;
        if (error.empty()) applied.succeeded_ids.emplace_back(id);
        else applied.failed.emplace_back(id, error);
        if (--remaining) return;
        auto reason = applied.failed.empty() ? std::string{} : applied.failed.front().second;
        const auto phase = reason.empty() ? RequestPhase::Succeeded : RequestPhase::Failed;
        request.finish(phase, std::move(reason), std::move(applied));
    }
};

// Parser input is thread-local. Restore the outer document on nested calls
// and exceptions so the loader never keeps a pointer to a dead string.
class ScopedListOverride {
public:
    ScopedListOverride(const std::string*& slot, const std::string& document)
        : slot_(slot), previous_(std::exchange(slot, &document)) {}
    ~ScopedListOverride() { slot_ = previous_; }
    ScopedListOverride(const ScopedListOverride&) = delete;
    ScopedListOverride& operator=(const ScopedListOverride&) = delete;

private:
    const std::string*& slot_;
    const std::string* previous_;
};

class ScopedLiveParserFlags {
public:
    ScopedLiveParserFlags(bool skip_hooks, bool skip_notify, bool in_transaction = false)
        : prev_hooks_(std::exchange(tls_skip_hooks(), skip_hooks)),
          prev_notify_(std::exchange(tls_skip_notify(), skip_notify)),
          prev_tx_(std::exchange(tls_in_transaction(), in_transaction || tls_in_transaction())) {}
    ~ScopedLiveParserFlags() {
        tls_skip_hooks() = prev_hooks_;
        tls_skip_notify() = prev_notify_;
        tls_in_transaction() = prev_tx_;
    }
    ScopedLiveParserFlags(const ScopedLiveParserFlags&) = delete;
    ScopedLiveParserFlags& operator=(const ScopedLiveParserFlags&) = delete;

    static bool& tls_skip_hooks() noexcept {
        static thread_local bool flag = false;
        return flag;
    }
    static bool& tls_skip_notify() noexcept {
        static thread_local bool flag = false;
        return flag;
    }
    static bool& tls_in_transaction() noexcept {
        static thread_local bool flag = false;
        return flag;
    }

private:
    bool prev_hooks_;
    bool prev_notify_;
    bool prev_tx_;
};

inline uint32_t effective_declared_mask(const LiveSongSpec& spec) {
    if (spec.declared_class_mask != 0) return spec.declared_class_mask & 0x1Fu;
    if (!spec.aff_files.empty()) {
        uint32_t mask = 0;
        for (const auto& [rc, fname] : spec.aff_files) {
            if (rc >= 0 && rc <= 4 && !fname.empty()) {
                mask |= (1u << static_cast<uint32_t>(rc));
            }
        }
        if (mask != 0) return mask;
    }
    uint32_t mask = 0x07u; /* 0..2 always declared */
    if (spec.rating_class >= 0 && spec.rating_class <= 4) {
        mask |= (1u << static_cast<uint32_t>(spec.rating_class));
    }
    return mask;
}

} // namespace live_catalog_detail
} // namespace ark::runtime
