#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <string>
#include <string_view>

#include "ark/core/json.hpp"

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    if (!data || size > 262144u) return 0;
    const std::string_view input(reinterpret_cast<const char*>(data), size);
    std::string err;
    const auto parsed = ark::core::json::parse(input, &err);
    if (parsed.has_value()) {
        const std::string wire = ark::core::json::serialize(*parsed);
        std::string re_err;
        const auto reparsed = ark::core::json::parse(wire, &re_err);
        if (!reparsed.has_value()) {
            std::abort();
        }
    }
    return 0;
}
