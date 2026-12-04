#pragma once

#include <cstdint>
#include <filesystem>
#include <span>
#include <string>
#include <string_view>

namespace ark::runtime {

class IWasmHostPort {
public:
    static constexpr uint32_t kDefaultMemoryMiB = 16;
    static constexpr uint32_t kMaxMemoryMiB = 64;
    static constexpr uint32_t kDefaultFuel = 2'000'000;
    static constexpr uint32_t kMaxFuel = 10'000'000;
    static constexpr uint32_t kMaxBinaryBytes = 4u * 1024u * 1024u;

    virtual ~IWasmHostPort() = default;
    virtual bool load(std::string_view mod_id, const std::filesystem::path& root,
                      std::string_view entry, uint32_t memory_mib, uint32_t capabilities, std::string& error) = 0;
    virtual void unload(std::string_view mod_id) = 0;
};

} // namespace ark::runtime
