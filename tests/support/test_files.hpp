#pragma once

#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <stdexcept>
#include <string>

#include "support/test_assert.hpp"

namespace ark::tests::files {

namespace fs = std::filesystem;

inline fs::path make_temp_dir(const char* prefix) {
    static std::atomic<uint64_t> counter{0};
    const auto now = std::chrono::steady_clock::now().time_since_epoch().count();
    const auto root = fs::temp_directory_path();
    // CTest processes can share both a clock tick and a process-local sequence.
    // Only the process that created the directory is allowed to clean it up.
    for (unsigned attempt = 0; attempt < 64; ++attempt) {
        const auto seq = counter.fetch_add(1, std::memory_order_relaxed);
        const auto dir = root / (std::string(prefix) + "_" + std::to_string(now) + "_" + std::to_string(seq));
        if (fs::create_directory(dir)) return dir;
    }
    throw std::runtime_error(std::string("Failed to reserve test directory for ") + prefix);
}

class ScopedTempDir final {
public:
    explicit ScopedTempDir(const char* prefix) : path_(make_temp_dir(prefix)) {}
    ~ScopedTempDir() {
        std::error_code ec;
        fs::remove_all(path_, ec);
    }
    ScopedTempDir(const ScopedTempDir&) = delete;
    ScopedTempDir& operator=(const ScopedTempDir&) = delete;

    const fs::path& path() const noexcept { return path_; }
    operator const fs::path&() const noexcept { return path_; }
    fs::path operator/(const fs::path& rel) const { return path_ / rel; }

private:
    fs::path path_;
};

inline void write_text_file(const fs::path& p, const std::string& content) {
    std::error_code ec;
    fs::create_directories(p.parent_path(), ec);
    std::ofstream ofs(p, std::ios::binary | std::ios::trunc);
    ARK_CHECK(ofs.is_open());
    ofs.write(content.data(), static_cast<std::streamsize>(content.size()));
    ARK_CHECK(ofs.good());
}

inline void write_bytes_file(const fs::path& p, const void* data, size_t len) {
    std::error_code ec;
    fs::create_directories(p.parent_path(), ec);
    std::ofstream ofs(p, std::ios::binary | std::ios::trunc);
    ARK_CHECK(ofs.is_open());
    if (len > 0) ofs.write(static_cast<const char*>(data), static_cast<std::streamsize>(len));
    ARK_CHECK(ofs.good());
}

inline std::string read_text_file(const fs::path& p) {
    std::ifstream ifs(p, std::ios::binary);
    if (!ifs.is_open()) return {};
    std::ostringstream ss;
    ss << ifs.rdbuf();
    return ss.str();
}

} // namespace ark::tests::files
