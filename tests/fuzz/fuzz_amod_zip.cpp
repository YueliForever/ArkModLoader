#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>

#include "data/amod_package.hpp"
#include "data/zip_archive.hpp"

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    if (!data || size == 0 || size > 262144u) return 0;

    // 1. Fuzz repository index JSON parser + *.lowiro.com URL isolation directly in memory
    if (data[0] == '{' || data[0] == ' ' || data[0] == '\t' || data[0] == '\n') {
        const std::string_view sv(reinterpret_cast<const char*>(data), size);
        (void)ark::runtime::data::AmodRepositoryIndex::parse_and_verify(sv);
    }

    // 2. Fuzz SecureZipExtractor + AmodPackageVerifier against raw bytes with strict size caps
    namespace fs = std::filesystem;
    static const fs::path work_root = fs::temp_directory_path() / "ark_fuzz_amod_zip";
    std::error_code ec;
    fs::create_directories(work_root, ec);

    const fs::path archive_path = work_root / "input.amod";
    const fs::path zip_out_dir = work_root / "zip_out";
    const fs::path amod_stage_dir = work_root / "amod_stage";
    fs::remove_all(zip_out_dir, ec);
    fs::remove_all(amod_stage_dir, ec);

    {
        std::ofstream ofs(archive_path, std::ios::binary | std::ios::trunc);
        if (!ofs.is_open()) return 0;
        ofs.write(reinterpret_cast<const char*>(data), static_cast<std::streamsize>(size));
    }

    ark::runtime::ZipExtractOptions zopts;
    zopts.max_entries = 32u;
    zopts.max_entry_bytes = 65536u;
    zopts.max_total_bytes = 262144u;
    (void)ark::runtime::SecureZipExtractor::extract(archive_path.string(), zip_out_dir.string(), zopts);

    ark::runtime::data::AmodVerifyOptions vopts;
    vopts.require_trusted_signature = false;
    vopts.extract_payload = false;
    vopts.max_archive_bytes = 262144u;
    (void)ark::runtime::data::AmodPackageVerifier::verify_package(archive_path, amod_stage_dir, nullptr, vopts);

    fs::remove_all(zip_out_dir, ec);
    fs::remove_all(amod_stage_dir, ec);
    fs::remove(archive_path, ec);
    return 0;
}
