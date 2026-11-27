#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "chart_service/aff_document.hpp"

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    if (!data || size > 262144u) return 0;
    const std::string_view input(reinterpret_cast<const char*>(data), size);
    std::vector<std::string> warnings;
    const auto doc = ark::runtime::AffDocument::parse(input, &warnings);
    (void)doc.compute_stats();
    const std::string serialized = doc.serialize();
    const auto reparsed = ark::runtime::AffDocument::parse(serialized, nullptr);
    (void)reparsed.compute_stats();
    return 0;
}
