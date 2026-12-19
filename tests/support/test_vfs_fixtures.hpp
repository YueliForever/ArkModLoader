#pragma once

#include <cstring>
#include <memory>
#include <string>
#include <vector>

#include "cocos312/game_string.hpp"

namespace ark::tests {

inline int g_purge_calls = 0;
inline void mock_purge_cached_entries(void*) { ++g_purge_calls; }

inline std::vector<std::unique_ptr<char[]>> g_mock_heap_allocs;

// The bridge is process-wide. A failed ARK_CHECK returns from the test before
// any trailing reset, so restore both allocator functions on every exit.
class ScopedGameStringAllocator final {
    using Bridge = ark::bindings::GameStdStringBridge;
    Bridge::AssignFn assign_ = Bridge::bound_assign_fn();
    Bridge::DeleteFn delete_ = Bridge::bound_delete_fn();
    size_t heap_size_ = g_mock_heap_allocs.size();
    int purge_calls_ = g_purge_calls;
public:
    explicit ScopedGameStringAllocator(Bridge::AssignFn assign, Bridge::DeleteFn release = nullptr) {
        Bridge::bind_assign_fn(assign);
        Bridge::bind_delete_fn(release);
    }
    ~ScopedGameStringAllocator() {
        Bridge::bind_assign_fn(assign_);
        Bridge::bind_delete_fn(delete_);
        g_mock_heap_allocs.resize(heap_size_);
        g_purge_calls = purge_calls_;
    }
    ScopedGameStringAllocator(const ScopedGameStringAllocator&) = delete;
    ScopedGameStringAllocator& operator=(const ScopedGameStringAllocator&) = delete;
};

inline ark::bindings::GameStdString* mock_game_string_assign(
    ark::bindings::GameStdString* dst, const char* data, size_t len) {
    auto buf = std::make_unique<char[]>(len + 1);
    std::memcpy(buf.get(), data, len);
    buf[len] = '\0';
    dst->l.cap_flag = (static_cast<uint64_t>(len + 1) | 1ull);
    dst->l.size = static_cast<uint64_t>(len);
    dst->l.ptr = buf.get();
    g_mock_heap_allocs.push_back(std::move(buf));
    return dst;
}

inline ark::bindings::GameStdString mock_orig_full_path(
    const void*, const ark::bindings::GameStdString* filename) {
    ark::bindings::GameStdString out{};
    std::string fallback = "assets/" + std::string(filename->view());
    ark::bindings::GameStdStringBridge::init_from_view(&out, fallback);
    return out;
}

inline bool mock_orig_is_file_exist(const void*, const ark::bindings::GameStdString*) {
    return false;
}

inline ark::bindings::GameStdString mock_get_string_from_file(
    const void*, const ark::bindings::GameStdString* filename) {
    ark::bindings::GameStdString out{};
    if (filename->view() == "songs/songlist") {
        ark::bindings::GameStdStringBridge::init_from_view(
            &out, R"({"songs":[{"id":"base_song"}]})");
    } else if (filename->view() == "songs/packlist") {
        ark::bindings::GameStdStringBridge::init_from_view(
            &out, R"({"packs":[{"id":"base"}]})");
    }
    return out;
}

} // namespace ark::tests
