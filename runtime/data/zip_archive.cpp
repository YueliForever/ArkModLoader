#include "data/zip_archive.hpp"

#include "ark/core/crc32.hpp"
#ifndef MINIZ_NO_ZLIB_COMPATIBLE_NAMES
#define MINIZ_NO_ZLIB_COMPATIBLE_NAMES
#endif
#include "miniz.h"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <set>
#include <vector>

namespace ark::runtime {
namespace {

namespace fs = std::filesystem;

std::string to_lower_ascii(std::string_view sv) {
    std::string out(sv);
    for (char& c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return out;
}

bool path_is_inside_root(const fs::path& candidate, const fs::path& root) {
    std::error_code ec;
    const fs::path norm_root = fs::weakly_canonical(root, ec);
    if (ec) return false;
    const fs::path norm_cand = fs::weakly_canonical(candidate, ec);
    if (ec) return false;
    auto r_it = norm_root.begin();
    auto c_it = norm_cand.begin();
    for (; r_it != norm_root.end(); ++r_it, ++c_it) {
        if (c_it == norm_cand.end() || *r_it != *c_it) return false;
    }
    return true;
}

struct StreamReadContext {
    std::ifstream* stream = nullptr;
    uint64_t file_size = 0;
};

size_t mz_ifstream_read(void* opaque, mz_uint64 file_ofs, void* buf, size_t n) {
    auto* ctx = static_cast<StreamReadContext*>(opaque);
    if (!ctx || !ctx->stream || !buf || n == 0) return 0;
    if (file_ofs >= ctx->file_size) return 0;
    const size_t avail = static_cast<size_t>(std::min<uint64_t>(n, ctx->file_size - file_ofs));
    ctx->stream->clear();
    ctx->stream->seekg(static_cast<std::streamoff>(file_ofs), std::ios::beg);
    if (!ctx->stream->good()) return 0;
    ctx->stream->read(static_cast<char*>(buf), static_cast<std::streamsize>(avail));
    const std::streamsize got = ctx->stream->gcount();
    return got > 0 ? static_cast<size_t>(got) : 0u;
}

struct MzReaderGuard {
    mz_zip_archive* zip = nullptr;
    ~MzReaderGuard() {
        if (zip) mz_zip_reader_end(zip);
    }
};

struct StreamingExtractContext {
    std::ofstream* ofs = nullptr;
    const ZipExtractOptions* opts = nullptr;
    uint64_t archive_total_so_far = 0;
    uint64_t written = 0;
    uint32_t running_crc = 0;
    uint8_t header_buf[4]{};
    size_t header_len = 0;
    bool magic_checked = false;
    bool allowed_native_shlib = false;
    std::string entry_name;
    std::string abort_error;
};

size_t mz_secure_write_callback(void* opaque, mz_uint64 /*file_ofs*/, const void* data, size_t n) {
    auto* ctx = static_cast<StreamingExtractContext*>(opaque);
    if (!ctx || !ctx->ofs || !ctx->opts) return 0;
    if (n == 0) return 0;
    if (!data) {
        ctx->abort_error = "Null decompression buffer for: " + ctx->entry_name;
        return 0;
    }

    const auto* bytes = static_cast<const uint8_t*>(data);

    // 1. Inspect first 4 bytes for blocked ELF/DEX magic (DEX always blocked; ELF blocked unless signed native shlib)
    if (!ctx->magic_checked) {
        const size_t take = std::min<size_t>(4u - ctx->header_len, n);
        std::memcpy(ctx->header_buf + ctx->header_len, bytes, take);
        ctx->header_len += take;
        if (ctx->header_len >= 4u) {
            ctx->magic_checked = true;
            const bool is_dex = ctx->header_buf[0] == 'd' && ctx->header_buf[1] == 'e' &&
                                ctx->header_buf[2] == 'x' && ctx->header_buf[3] == '\n';
            if (is_dex || (!ctx->allowed_native_shlib &&
                           SecureZipExtractor::has_blocked_binary_magic(ctx->header_buf, 4u))) {
                ctx->abort_error = "Blocked ELF/DEX binary payload: " + ctx->entry_name;
                return 0;
            }
        }
    }

    // 2. Enforce streaming per-entry & total archive ZIP-bomb limits BEFORE writing (overflow-safe)
    if (ctx->opts->max_entry_bytes > 0 &&
        (ctx->written > ctx->opts->max_entry_bytes ||
         n > ctx->opts->max_entry_bytes - ctx->written)) {
        ctx->abort_error = "ZIP entry exceeded maximum decompressed size limit: " + ctx->entry_name;
        return 0;
    }
    if (ctx->opts->max_total_bytes > 0 &&
        (ctx->archive_total_so_far > ctx->opts->max_total_bytes ||
         ctx->written > ctx->opts->max_total_bytes - ctx->archive_total_so_far ||
         n > ctx->opts->max_total_bytes - ctx->archive_total_so_far - ctx->written)) {
        ctx->abort_error = "ZIP archive exceeded total decompressed size limit";
        return 0;
    }

    // 3. Stream to disk & accumulate CRC-32
    ctx->running_crc = core::crc32_update(ctx->running_crc, bytes, n);
    ctx->ofs->write(reinterpret_cast<const char*>(bytes), static_cast<std::streamsize>(n));
    if (!(*ctx->ofs)) {
        ctx->abort_error = "I/O write failure extracting: " + ctx->entry_name;
        return 0;
    }
    ctx->written += n;
    return n;
}

} // namespace

bool SecureZipExtractor::has_zlib_deflate() noexcept {
    // Backed unconditionally by vendored miniz 3.1.2 across all platforms (including Windows MSVC).
    return true;
}

bool SecureZipExtractor::is_safe_relative_entry_path(std::string_view rel_path) noexcept {
    if (rel_path.empty() || rel_path.front() == '/') return false;
    for (char c : rel_path) {
        if (c == '\\' || c == ':' || c == '\0' || c == '\r' || c == '\n' || c == '\t') return false;
    }
    size_t depth = 0;
    size_t pos = 0;
    while (pos < rel_path.size()) {
        size_t slash = rel_path.find('/', pos);
        const std::string_view seg = (slash == std::string_view::npos)
                                         ? rel_path.substr(pos)
                                         : rel_path.substr(pos, slash - pos);
        if (seg.empty()) {
            if (slash == rel_path.size() - 1) break;
            return false;
        }
        if (seg == "." || seg == ".." || seg.size() > 180) return false;
        if (++depth > 10) return false;
        if (slash == std::string_view::npos) break;
        pos = slash + 1;
    }
    return depth > 0;
}

bool SecureZipExtractor::is_native_shared_lib_filename(std::string_view name) noexcept {
    const std::string lower = to_lower_ascii(name);
    for (std::string_view ext : {std::string_view(".so"), std::string_view(".dll"), std::string_view(".dylib")}) {
        if (lower.size() >= ext.size() &&
            lower.compare(lower.size() - ext.size(), ext.size(), ext) == 0) {
            return true;
        }
    }
    return false;
}

bool SecureZipExtractor::is_blocked_executable_filename(std::string_view name) noexcept {
    const std::string lower = to_lower_ascii(name);
    static constexpr std::string_view kBlocked[] = {
        ".so", ".dex", ".apk", ".jar", ".elf", ".sh", ".exe", ".dll",
        ".oat", ".odex", ".vdex", ".bat", ".cmd", ".dylib",
    };
    for (std::string_view ext : kBlocked) {
        if (lower.size() >= ext.size() &&
            lower.compare(lower.size() - ext.size(), ext.size(), ext) == 0) {
            return true;
        }
    }
    return false;
}

bool SecureZipExtractor::has_blocked_binary_magic(const uint8_t* data, size_t len) noexcept {
    if (!data || len < 4) return false;
    if (data[0] == 0x7Fu && data[1] == 'E' && data[2] == 'L' && data[3] == 'F') return true;
    if (data[0] == 'd' && data[1] == 'e' && data[2] == 'x' && data[3] == '\n') return true;
    return false;
}

ZipArchiveResult SecureZipExtractor::extract(const std::string& zip_path,
                                             const std::string& dest_dir,
                                             const ZipExtractOptions& opts) {
    ZipArchiveResult res;
    if (zip_path.empty() || dest_dir.empty()) {
        res.error = "Empty zip_path or dest_dir";
        return res;
    }

    std::error_code ec;
    const fs::path src(zip_path);
    const fs::path dst(dest_dir);
    if (!fs::is_regular_file(src, ec)) {
        res.error = "ZIP file does not exist";
        return res;
    }
    const auto file_size_u = fs::file_size(src, ec);
    if (ec || file_size_u < 22u) {
        res.error = "File is too small to be a valid ZIP archive";
        return res;
    }
    if (opts.max_total_bytes > 0 && file_size_u > opts.max_total_bytes) {
        res.error = "ZIP archive exceeds maximum size limit";
        return res;
    }

    std::ifstream ifs(src, std::ios::binary);
    if (!ifs.is_open()) {
        res.error = "Failed to open ZIP archive";
        return res;
    }

    fs::create_directories(dst, ec);
    if (ec) {
        res.error = "Failed to create destination directory";
        return res;
    }

    StreamReadContext read_ctx{&ifs, static_cast<uint64_t>(file_size_u)};
    mz_zip_archive zip{};
    zip.m_pRead = &mz_ifstream_read;
    zip.m_pIO_opaque = &read_ctx;

    if (!mz_zip_reader_init(&zip, static_cast<mz_uint64>(file_size_u),
                            MZ_ZIP_FLAG_DO_NOT_SORT_CENTRAL_DIRECTORY)) {
        const mz_zip_error zerr = mz_zip_get_last_error(&zip);
        res.error = "Invalid ZIP archive (" + std::string(mz_zip_get_error_string(zerr)) + ")";
        return res;
    }
    MzReaderGuard reader_guard{&zip};

    const mz_uint num_entries = mz_zip_reader_get_num_files(&zip);
    if (num_entries == 0) {
        res.error = "ZIP archive contains no entries";
        return res;
    }
    if (opts.max_entries > 0 && num_entries > opts.max_entries) {
        res.error = "ZIP archive exceeds maximum entry count limit";
        return res;
    }

    std::set<std::string> seen_entries;

    for (mz_uint i = 0; i < num_entries; ++i) {
        const mz_uint raw_name_len = mz_zip_reader_get_filename(&zip, i, nullptr, 0);
        if (raw_name_len == 0 || raw_name_len > MZ_ZIP_MAX_ARCHIVE_FILENAME_SIZE) {
            res.error = "Invalid or oversized ZIP entry filename";
            return res;
        }

        mz_zip_archive_file_stat st{};
        if (!mz_zip_reader_file_stat(&zip, i, &st)) {
            res.error = "Corrupt ZIP central directory entry";
            return res;
        }

        const std::string entry_name(st.m_filename);
        if (st.m_is_encrypted || (st.m_bit_flag & 0x01u) != 0) {
            res.error = "Encrypted ZIP entries are not supported: " + entry_name;
            return res;
        }
        if (st.m_method != 0 /* STORED */ && st.m_method != 8 /* DEFLATE */) {
            res.error = "Unsupported ZIP compression method (" +
                        std::to_string(st.m_method) + ") in: " + entry_name;
            return res;
        }

        if (!is_safe_relative_entry_path(entry_name)) {
            res.error = "Rejected unsafe ZIP path: " + entry_name;
            return res;
        }
        if (!seen_entries.insert(entry_name).second) {
            res.error = "Duplicate ZIP entry rejected: " + entry_name;
            return res;
        }

        const bool is_dir = st.m_is_directory || entry_name.back() == '/';
        const fs::path target = dst / fs::path(entry_name);
        if (!path_is_inside_root(target, dst)) {
            res.error = "ZIP path escapes destination root: " + entry_name;
            return res;
        }
        if (is_dir) {
            fs::create_directories(target, ec);
            continue;
        }

        const bool allowed_native_shlib =
            opts.allow_native_shared_libs && is_native_shared_lib_filename(entry_name);
        if (!allowed_native_shlib && is_blocked_executable_filename(entry_name)) {
            res.error = "Blocked executable/native binary in ZIP: " + entry_name;
            return res;
        }

        if (opts.max_entry_bytes > 0 && st.m_uncomp_size > opts.max_entry_bytes) {
            res.error = "ZIP entry exceeds maximum uncompressed size limit: " + entry_name;
            return res;
        }
        if (opts.verify_uncompressed_size && st.m_method == 0 && st.m_comp_size != st.m_uncomp_size) {
            res.error = "ZIP uncompressed size mismatch in: " + entry_name;
            return res;
        }

        fs::create_directories(target.parent_path(), ec);
        std::ofstream ofs(target, std::ios::binary | std::ios::trunc);
        if (!ofs.is_open()) {
            res.error = "Failed to open output file: " + entry_name;
            return res;
        }

        auto abort_entry = [&](std::string msg) -> ZipArchiveResult {
            ofs.close();
            fs::remove(target, ec);
            res.error = std::move(msg);
            return res;
        };

        StreamingExtractContext cb_ctx;
        cb_ctx.ofs = &ofs;
        cb_ctx.opts = &opts;
        cb_ctx.archive_total_so_far = res.total_bytes;
        cb_ctx.allowed_native_shlib = allowed_native_shlib;
        cb_ctx.entry_name = entry_name;

        const mz_bool ok_extract = mz_zip_reader_extract_to_callback(
            &zip, i, &mz_secure_write_callback, &cb_ctx, 0);

        if (!ok_extract) {
            if (!cb_ctx.abort_error.empty()) {
                return abort_entry(std::move(cb_ctx.abort_error));
            }
            const mz_zip_error zerr = mz_zip_get_last_error(&zip);
            if (zerr == MZ_ZIP_CRC_CHECK_FAILED ||
                (zerr == MZ_ZIP_DECOMPRESSION_FAILED && cb_ctx.written == st.m_uncomp_size &&
                 cb_ctx.running_crc != st.m_crc32)) {
                return abort_entry("ZIP CRC-32 mismatch in: " + entry_name);
            }
            if (zerr == MZ_ZIP_UNEXPECTED_DECOMPRESSED_SIZE ||
                (zerr == MZ_ZIP_DECOMPRESSION_FAILED && cb_ctx.written != st.m_uncomp_size &&
                 cb_ctx.running_crc == st.m_crc32)) {
                return abort_entry("ZIP uncompressed size mismatch in: " + entry_name);
            }
            return abort_entry("ZIP extraction error (" +
                               std::string(mz_zip_get_error_string(zerr)) + ") in: " + entry_name);
        }

        if (opts.verify_uncompressed_size && cb_ctx.written != st.m_uncomp_size) {
            return abort_entry("ZIP uncompressed size mismatch in: " + entry_name);
        }
        if (opts.verify_crc32 && cb_ctx.running_crc != st.m_crc32) {
            return abort_entry("ZIP CRC-32 mismatch in: " + entry_name);
        }

        ofs.flush();
        if (!ofs.good()) {
            return abort_entry("I/O flush failure extracting: " + entry_name);
        }

        ++res.file_count;
        res.total_bytes += cb_ctx.written;
    }

    res.ok = true;
    return res;
}

std::vector<std::pair<std::string, std::string>> SecureZipExtractor::read_matching_entries(
    const std::string& zip_path,
    std::string_view prefix,
    std::string_view suffix,
    size_t max_entry_bytes,
    size_t max_entries) {
    std::vector<std::pair<std::string, std::string>> out;
    if (zip_path.empty() || max_entry_bytes == 0 || max_entries == 0) return out;

    std::error_code ec;
    const uint64_t fsize = fs::file_size(fs::path(zip_path), ec);
    if (ec || fsize < 22u) return out;

    std::ifstream ifs(zip_path, std::ios::binary);
    if (!ifs.is_open()) return out;

    StreamReadContext read_ctx{&ifs, fsize};
    mz_zip_archive zip{};
    zip.m_pRead = &mz_ifstream_read;
    zip.m_pIO_opaque = &read_ctx;
    if (!mz_zip_reader_init(&zip, fsize, 0)) return out;
    MzReaderGuard guard{&zip};

    const mz_uint num_files = mz_zip_reader_get_num_files(&zip);
    for (mz_uint i = 0; i < num_files && out.size() < max_entries; ++i) {
        mz_zip_archive_file_stat st{};
        if (!mz_zip_reader_file_stat(&zip, i, &st)) continue;
        if (st.m_is_directory || st.m_uncomp_size == 0 || st.m_uncomp_size > max_entry_bytes) continue;
        const std::string_view name(st.m_filename);
        if (!prefix.empty() && !name.starts_with(prefix)) continue;
        if (!suffix.empty() && !name.ends_with(suffix)) continue;
        if (!is_safe_relative_entry_path(name)) continue;

        std::string content(static_cast<size_t>(st.m_uncomp_size), '\0');
        if (!mz_zip_reader_extract_to_mem(&zip, i, content.data(), content.size(), 0)) continue;
        out.emplace_back(std::string(name), std::move(content));
    }
    std::sort(out.begin(), out.end(),
              [](const auto& a, const auto& b) { return a.first < b.first; });
    return out;
}

} // namespace ark::runtime
