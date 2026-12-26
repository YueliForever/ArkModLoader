#pragma once

#include <cstdint>
#include <string>
#include <utility>

namespace ark::runtime {

// Song::getAffPath and the initial parser share the loader thread. Consume the
// hint once. A path lookup alone must never activate an extension session.
struct NativeAffSource {
    std::string song_id;
    std::string path;
    int32_t difficulty = -1;
    uint64_t revision = 0;

    static NativeAffSource& pending() {
        static thread_local NativeAffSource source;
        return source;
    }
    static NativeAffSource take() { return std::exchange(pending(), {}); }
};

} // namespace ark::runtime
