#include "data/package_repackager.hpp"

#include "ark/core/crc32.hpp"
#include "ark/core/fs_utf8.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <set>
#include <utility>

#if defined(ARK_HAS_MINIZ) && ARK_HAS_MINIZ
#include "miniz.h"
#endif

namespace ark::runtime::data {
namespace {

namespace fs = std::filesystem;

constexpr uint32_t kMhMagic64 = 0xFEEDFACFu;
constexpr uint32_t kCpuTypeArm64 = 0x0100000Cu;
constexpr uint32_t kLcSegment64 = 0x19u;
constexpr uint32_t kLcCodeSignature = 0x1Du;
constexpr uint64_t kArm64PageSize = 0x4000ull;

uint32_t read_u32_le(const uint8_t* p) noexcept {
    return static_cast<uint32_t>(p[0]) |
           (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) |
           (static_cast<uint32_t>(p[3]) << 24);
}

uint64_t read_u64_le(const uint8_t* p) noexcept {
    return static_cast<uint64_t>(read_u32_le(p)) |
           (static_cast<uint64_t>(read_u32_le(p + 4)) << 32);
}

void write_u16_le(uint8_t* p, uint16_t v) noexcept {
    p[0] = static_cast<uint8_t>(v & 0xFFu);
    p[1] = static_cast<uint8_t>((v >> 8) & 0xFFu);
}

void write_u32_le(uint8_t* p, uint32_t v) noexcept {
    p[0] = static_cast<uint8_t>(v & 0xFFu);
    p[1] = static_cast<uint8_t>((v >> 8) & 0xFFu);
    p[2] = static_cast<uint8_t>((v >> 16) & 0xFFu);
    p[3] = static_cast<uint8_t>((v >> 24) & 0xFFu);
}

void write_u64_le(uint8_t* p, uint64_t v) noexcept {
    write_u32_le(p, static_cast<uint32_t>(v & 0xFFFFFFFFull));
    write_u32_le(p + 4, static_cast<uint32_t>((v >> 32) & 0xFFFFFFFFull));
}

uint64_t align_up(uint64_t value, uint64_t alignment) noexcept {
    return (value + alignment - 1ull) & ~(alignment - 1ull);
}

std::string to_lower_ascii(std::string_view s) {
    std::string out(s);
    for (char& ch : out) {
        if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch - 'A' + 'a');
    }
    return out;
}

std::string normalize_rel_path(std::string_view raw) {
    std::string s(raw);
    std::replace(s.begin(), s.end(), '\\', '/');
    while (!s.empty() && s.front() == '/') s.erase(s.begin());
    while (!s.empty() && s.back() == '/') s.pop_back();
    return s;
}

bool should_strip_bundle_rel(const std::string& rel) {
    if (rel == "_CodeSignature" || rel.starts_with("_CodeSignature/")) return true;
    if (rel.find("/_CodeSignature/") != std::string::npos || rel.ends_with("/_CodeSignature")) return true;
    if (rel == "SC_Info" || rel.starts_with("SC_Info/")) return true;
    if (rel == "embedded.mobileprovision" || rel == "CodeResources") return true;
    return false;
}

bool should_store_uncompressed(const std::string& rel) {
    const auto dot = rel.rfind('.');
    if (dot == std::string::npos) return false;
    const std::string ext = to_lower_ascii(std::string_view(rel).substr(dot));
    return ext == ".png" || ext == ".jpg" || ext == ".jpeg" || ext == ".webp" ||
           ext == ".ogg" || ext == ".mp3" || ext == ".aac" || ext == ".m4a" ||
           ext == ".mp4" || ext == ".mov" || ext == ".zip" || ext == ".gz" ||
           ext == ".xz" || ext == ".bz2" || ext == ".7z" || ext == ".woff2";
}

class StreamingZipWriter {
public:
    struct CdEntry {
        std::string name;
        uint16_t method = 0;
        uint32_t crc32 = 0;
        uint64_t comp_size = 0;
        uint64_t uncomp_size = 0;
        uint64_t local_header_offset = 0;
        uint32_t external_attr = 0;
    };

    bool open(const fs::path& path, std::string* err) {
        out_.open(path, std::ios::binary | std::ios::trunc);
        if (!out_.is_open()) {
            if (err) *err = "Failed to open output archive for writing: " + core::path_to_utf8(path);
            return false;
        }
        offset_ = 0;
        entries_.clear();
        return true;
    }

    bool write_memory_entry(const std::string& name, const uint8_t* data, size_t size,
                            bool executable, bool try_deflate, std::string* err) {
        const uint32_t crc = core::crc32_compute(data, size);
        uint16_t method = 0;
        std::vector<uint8_t> deflated;
        const uint8_t* payload = data;
        size_t payload_size = size;

#if defined(ARK_HAS_MINIZ) && ARK_HAS_MINIZ
        if (try_deflate && size >= 64u && size <= (64u << 20)) {
            mz_ulong bound = mz_compressBound(static_cast<mz_ulong>(size));
            deflated.resize(bound);
            mz_stream strm{};
            if (mz_deflateInit2(&strm, MZ_BEST_SPEED, MZ_DEFLATED, -MZ_DEFAULT_WINDOW_BITS, 8, MZ_DEFAULT_STRATEGY) == MZ_OK) {
                strm.next_in = data;
                strm.avail_in = static_cast<unsigned int>(size);
                strm.next_out = deflated.data();
                strm.avail_out = static_cast<unsigned int>(deflated.size());
                const int rc = mz_deflate(&strm, MZ_FINISH);
                const size_t out_len = static_cast<size_t>(strm.total_out);
                mz_deflateEnd(&strm);
                if (rc == MZ_STREAM_END && out_len < size) {
                    deflated.resize(out_len);
                    payload = deflated.data();
                    payload_size = out_len;
                    method = 8;
                }
            }
        }
#else
        (void)try_deflate;
#endif

        return write_raw_entry(name, method, crc, payload, payload_size, size, executable, err);
    }

    bool write_file_entry(const std::string& name, const fs::path& src_path,
                          bool executable, bool try_deflate, std::string* err) {
        std::error_code ec;
        const uint64_t fsize = fs::file_size(src_path, ec);
        if (ec) {
            if (err) *err = "Failed to stat file: " + core::path_to_utf8(src_path);
            return false;
        }
        // Compress smaller compressible files in memory; stream large / already-compressed files directly.
        if (try_deflate && fsize <= (16ull << 20)) {
            std::ifstream in(src_path, std::ios::binary);
            if (!in.is_open()) {
                if (err) *err = "Failed to open input file: " + core::path_to_utf8(src_path);
                return false;
            }
            std::vector<uint8_t> buf(static_cast<size_t>(fsize));
            if (fsize > 0 && !in.read(reinterpret_cast<char*>(buf.data()), static_cast<std::streamsize>(fsize))) {
                if (err) *err = "Failed to read input file: " + core::path_to_utf8(src_path);
                return false;
            }
            return write_memory_entry(name, buf.data(), buf.size(), executable, true, err);
        }

        // Streaming pass 1: compute CRC32 without holding file in RAM
        std::ifstream in(src_path, std::ios::binary);
        if (!in.is_open()) {
            if (err) *err = "Failed to open input file: " + core::path_to_utf8(src_path);
            return false;
        }
        std::array<uint8_t, 131072> chunk{};
        uint32_t crc = 0;
        uint64_t total = 0;
        while (in) {
            in.read(reinterpret_cast<char*>(chunk.data()), static_cast<std::streamsize>(chunk.size()));
            const std::streamsize got = in.gcount();
            if (got > 0) {
                crc = core::crc32_update(crc, chunk.data(), static_cast<size_t>(got));
                total += static_cast<uint64_t>(got);
            }
        }
        if (total != fsize) {
            if (err) *err = "File size changed during packaging: " + core::path_to_utf8(src_path);
            return false;
        }

        in.clear();
        in.seekg(0, std::ios::beg);
        if (!begin_local_entry(name, 0, crc, total, total, executable, err)) return false;

        uint64_t remaining = total;
        while (remaining > 0) {
            const size_t want = static_cast<size_t>(std::min<uint64_t>(chunk.size(), remaining));
            in.read(reinterpret_cast<char*>(chunk.data()), static_cast<std::streamsize>(want));
            const std::streamsize got = in.gcount();
            if (got <= 0) {
                if (err) *err = "Unexpected EOF while streaming file: " + core::path_to_utf8(src_path);
                return false;
            }
            out_.write(reinterpret_cast<const char*>(chunk.data()), got);
            if (!out_.good()) {
                if (err) *err = "Disk write failed while creating IPA";
                return false;
            }
            offset_ += static_cast<uint64_t>(got);
            remaining -= static_cast<uint64_t>(got);
        }
        return true;
    }

    bool finalize(uint64_t* out_total_bytes, std::string* err) {
        const uint64_t cd_offset = offset_;
        for (const auto& e : entries_) {
            const bool need_zip64 = (e.comp_size >= 0xFFFFFFFFull || e.uncomp_size >= 0xFFFFFFFFull ||
                                     e.local_header_offset >= 0xFFFFFFFFull);
            std::vector<uint8_t> extra;
            if (need_zip64) {
                extra.resize(4 + 24);
                write_u16_le(extra.data() + 0, 0x0001u);
                write_u16_le(extra.data() + 2, 24u);
                write_u64_le(extra.data() + 4, e.uncomp_size);
                write_u64_le(extra.data() + 12, e.comp_size);
                write_u64_le(extra.data() + 20, e.local_header_offset);
            }
            uint8_t hdr[46]{};
            write_u32_le(hdr + 0, 0x02014B50u);
            write_u16_le(hdr + 4, static_cast<uint16_t>((3u << 8) | (need_zip64 ? 45u : 20u))); // UNIX
            write_u16_le(hdr + 6, need_zip64 ? 45u : 20u);
            write_u16_le(hdr + 8, 0u);
            write_u16_le(hdr + 10, e.method);
            write_u16_le(hdr + 12, 0u);
            write_u16_le(hdr + 14, 0x5421u); // fixed deterministic DOS date
            write_u32_le(hdr + 16, e.crc32);
            write_u32_le(hdr + 20, need_zip64 ? 0xFFFFFFFFu : static_cast<uint32_t>(e.comp_size));
            write_u32_le(hdr + 24, need_zip64 ? 0xFFFFFFFFu : static_cast<uint32_t>(e.uncomp_size));
            write_u16_le(hdr + 28, static_cast<uint16_t>(e.name.size()));
            write_u16_le(hdr + 30, static_cast<uint16_t>(extra.size()));
            write_u16_le(hdr + 32, 0u);
            write_u16_le(hdr + 34, 0u);
            write_u16_le(hdr + 36, 0u);
            write_u32_le(hdr + 38, e.external_attr);
            write_u32_le(hdr + 42, need_zip64 ? 0xFFFFFFFFu : static_cast<uint32_t>(e.local_header_offset));
            if (!write_bytes(hdr, sizeof(hdr), err)) return false;
            if (!write_bytes(reinterpret_cast<const uint8_t*>(e.name.data()), e.name.size(), err)) return false;
            if (!extra.empty() && !write_bytes(extra.data(), extra.size(), err)) return false;
        }
        const uint64_t cd_size = offset_ - cd_offset;
        const bool need_z64_eocd = (entries_.size() >= 0xFFFFu || cd_size >= 0xFFFFFFFFull || cd_offset >= 0xFFFFFFFFull);
        if (need_z64_eocd) {
            const uint64_t z64_eocd_off = offset_;
            uint8_t z64[56]{};
            write_u32_le(z64 + 0, 0x06064B50u);
            write_u64_le(z64 + 4, 44ull);
            write_u16_le(z64 + 12, static_cast<uint16_t>((3u << 8) | 45u));
            write_u16_le(z64 + 14, 45u);
            write_u32_le(z64 + 16, 0u);
            write_u32_le(z64 + 20, 0u);
            write_u64_le(z64 + 24, entries_.size());
            write_u64_le(z64 + 32, entries_.size());
            write_u64_le(z64 + 40, cd_size);
            write_u64_le(z64 + 48, cd_offset);
            if (!write_bytes(z64, sizeof(z64), err)) return false;

            uint8_t loc[20]{};
            write_u32_le(loc + 0, 0x07064B50u);
            write_u32_le(loc + 4, 0u);
            write_u64_le(loc + 8, z64_eocd_off);
            write_u32_le(loc + 16, 1u);
            if (!write_bytes(loc, sizeof(loc), err)) return false;
        }

        uint8_t eocd[22]{};
        write_u32_le(eocd + 0, 0x06054B50u);
        write_u16_le(eocd + 4, 0u);
        write_u16_le(eocd + 6, 0u);
        const uint16_t cnt16 = entries_.size() >= 0xFFFFu ? 0xFFFFu : static_cast<uint16_t>(entries_.size());
        write_u16_le(eocd + 8, cnt16);
        write_u16_le(eocd + 10, cnt16);
        write_u32_le(eocd + 12, cd_size >= 0xFFFFFFFFull ? 0xFFFFFFFFu : static_cast<uint32_t>(cd_size));
        write_u32_le(eocd + 16, cd_offset >= 0xFFFFFFFFull ? 0xFFFFFFFFu : static_cast<uint32_t>(cd_offset));
        write_u16_le(eocd + 20, 0u);
        if (!write_bytes(eocd, sizeof(eocd), err)) return false;

        out_.flush();
        out_.close();
        if (!out_) {
            if (err) *err = "Failed closing IPA archive";
            return false;
        }
        if (out_total_bytes) *out_total_bytes = offset_;
        return true;
    }

private:
    bool write_bytes(const uint8_t* ptr, size_t n, std::string* err) {
        if (n == 0) return true;
        out_.write(reinterpret_cast<const char*>(ptr), static_cast<std::streamsize>(n));
        if (!out_.good()) {
            if (err) *err = "Disk write failed while finalizing IPA";
            return false;
        }
        offset_ += n;
        return true;
    }

    bool begin_local_entry(const std::string& name, uint16_t method, uint32_t crc,
                           uint64_t comp_size, uint64_t uncomp_size, bool executable, std::string* err) {
        if (name.size() > 65535u) {
            if (err) *err = "ZIP entry path too long";
            return false;
        }
        const uint64_t local_off = offset_;
        const bool need_zip64 = (comp_size >= 0xFFFFFFFFull || uncomp_size >= 0xFFFFFFFFull);
        std::vector<uint8_t> extra;
        if (need_zip64) {
            extra.resize(20);
            write_u16_le(extra.data() + 0, 0x0001u);
            write_u16_le(extra.data() + 2, 16u);
            write_u64_le(extra.data() + 4, uncomp_size);
            write_u64_le(extra.data() + 12, comp_size);
        }
        uint8_t lfh[30]{};
        write_u32_le(lfh + 0, 0x04034B50u);
        write_u16_le(lfh + 4, need_zip64 ? 45u : 20u);
        write_u16_le(lfh + 6, 0u);
        write_u16_le(lfh + 8, method);
        write_u16_le(lfh + 10, 0u);
        write_u16_le(lfh + 12, 0x5421u);
        write_u32_le(lfh + 14, crc);
        write_u32_le(lfh + 18, need_zip64 ? 0xFFFFFFFFu : static_cast<uint32_t>(comp_size));
        write_u32_le(lfh + 22, need_zip64 ? 0xFFFFFFFFu : static_cast<uint32_t>(uncomp_size));
        write_u16_le(lfh + 26, static_cast<uint16_t>(name.size()));
        write_u16_le(lfh + 28, static_cast<uint16_t>(extra.size()));

        if (!write_bytes(lfh, sizeof(lfh), err)) return false;
        if (!write_bytes(reinterpret_cast<const uint8_t*>(name.data()), name.size(), err)) return false;
        if (!extra.empty() && !write_bytes(extra.data(), extra.size(), err)) return false;

        CdEntry cd{};
        cd.name = name;
        cd.method = method;
        cd.crc32 = crc;
        cd.comp_size = comp_size;
        cd.uncomp_size = uncomp_size;
        cd.local_header_offset = local_off;
        cd.external_attr = executable ? (0100755u << 16) : (0100644u << 16);
        entries_.push_back(std::move(cd));
        return true;
    }

    bool write_raw_entry(const std::string& name, uint16_t method, uint32_t crc,
                         const uint8_t* payload, size_t payload_size, size_t uncomp_size,
                         bool executable, std::string* err) {
        if (!begin_local_entry(name, method, crc, payload_size, uncomp_size, executable, err)) return false;
        return write_bytes(payload, payload_size, err);
    }

    std::ofstream out_;
    uint64_t offset_ = 0;
    std::vector<CdEntry> entries_;
};

} // namespace

bool strip_macho_code_signature(std::vector<uint8_t>& macho, std::string* out_error) {
    if (macho.size() < 32u) {
        if (out_error) *out_error = "Mach-O buffer too small";
        return false;
    }
    const uint32_t magic = read_u32_le(macho.data() + 0);
    const uint32_t cputype = read_u32_le(macho.data() + 4);
    const uint32_t ncmds = read_u32_le(macho.data() + 16);
    const uint32_t sizeofcmds = read_u32_le(macho.data() + 20);
    if (magic != kMhMagic64) {
        if (out_error) *out_error = "Unsupported Mach-O magic (expected thin 64-bit MH_MAGIC_64)";
        return false;
    }
    if (cputype != kCpuTypeArm64) {
        if (out_error) *out_error = "Unsupported Mach-O CPU type (expected ARM64)";
        return false;
    }
    if (32ull + sizeofcmds > macho.size()) {
        if (out_error) *out_error = "Mach-O load commands exceed file size";
        return false;
    }

    std::vector<std::vector<uint8_t>> kept;
    kept.reserve(ncmds);
    size_t linkedit_idx = static_cast<size_t>(-1);
    bool removed_sig = false;
    uint32_t sig_off = 0;
    uint32_t sig_sz = 0;

    size_t pos = 32;
    const size_t end_cmds = 32u + sizeofcmds;
    for (uint32_t i = 0; i < ncmds; ++i) {
        if (pos + 8u > end_cmds) {
            if (out_error) *out_error = "Truncated Mach-O load command";
            return false;
        }
        const uint32_t cmd = read_u32_le(macho.data() + pos);
        const uint32_t cmdsize = read_u32_le(macho.data() + pos + 4);
        if (cmdsize < 8u || pos + cmdsize > end_cmds) {
            if (out_error) *out_error = "Invalid Mach-O load command size";
            return false;
        }
        if (cmd == kLcCodeSignature && cmdsize >= 16u) {
            removed_sig = true;
            sig_off = read_u32_le(macho.data() + pos + 8);
            sig_sz = read_u32_le(macho.data() + pos + 12);
        } else {
            if (cmd == kLcSegment64 && cmdsize >= 72u) {
                if (std::strncmp(reinterpret_cast<const char*>(macho.data() + pos + 8), "__LINKEDIT", 10) == 0 &&
                    macho[pos + 8 + 10] == '\0') {
                    linkedit_idx = kept.size();
                }
            }
            kept.emplace_back(macho.begin() + static_cast<std::ptrdiff_t>(pos),
                              macho.begin() + static_cast<std::ptrdiff_t>(pos + cmdsize));
        }
        pos += cmdsize;
    }

    if (!removed_sig) return true;

    if (sig_off > 0 && sig_sz > 0 &&
        static_cast<uint64_t>(sig_off) + static_cast<uint64_t>(sig_sz) == macho.size()) {
        macho.resize(sig_off);
        if (linkedit_idx < kept.size()) {
            auto& le = kept[linkedit_idx];
            const uint64_t fileoff = read_u64_le(le.data() + 40);
            const uint64_t filesize = read_u64_le(le.data() + 48);
            if (fileoff <= sig_off && sig_off <= fileoff + filesize) {
                const uint64_t new_filesize = sig_off - fileoff;
                const uint64_t new_vmsize = align_up(std::max<uint64_t>(new_filesize, 1ull), kArm64PageSize);
                write_u64_le(le.data() + 32, new_vmsize);
                write_u64_le(le.data() + 48, new_filesize);
            }
        }
    }

    size_t new_sizeofcmds = 0;
    for (const auto& blob : kept) new_sizeofcmds += blob.size();
    if (new_sizeofcmds > sizeofcmds) {
        if (out_error) *out_error = "Unexpected load command growth while stripping signature";
        return false;
    }

    size_t wp = 32;
    for (const auto& blob : kept) {
        std::memcpy(macho.data() + wp, blob.data(), blob.size());
        wp += blob.size();
    }
    if (new_sizeofcmds < sizeofcmds) {
        std::memset(macho.data() + wp, 0, sizeofcmds - new_sizeofcmds);
    }
    write_u32_le(macho.data() + 16, static_cast<uint32_t>(kept.size()));
    write_u32_le(macho.data() + 20, static_cast<uint32_t>(new_sizeofcmds));
    return true;
}

bool macho_has_static_bridge(const uint8_t* data, size_t len) noexcept {
    if (!data || len < 32u) return false;
    if (read_u32_le(data) != kMhMagic64) return false;
    const uint32_t ncmds = read_u32_le(data + 16);
    const uint32_t sizeofcmds = read_u32_le(data + 20);
    if (32ull + sizeofcmds > len) return false;
    size_t pos = 32;
    const size_t end = 32u + sizeofcmds;
    for (uint32_t i = 0; i < ncmds; ++i) {
        if (pos + 8u > end) return false;
        const uint32_t cmd = read_u32_le(data + pos);
        const uint32_t cmdsize = read_u32_le(data + pos + 4);
        if (cmdsize < 8u || pos + cmdsize > end) return false;
        if (cmd == kLcSegment64 && cmdsize >= 72u) {
            if (std::strncmp(reinterpret_cast<const char*>(data + pos + 8), "__ARK_DATA", 10) == 0 &&
                data[pos + 8 + 10] == '\0') {
                return true;
            }
        }
        pos += cmdsize;
    }
    return false;
}

IosIpaRepackageResult repackage_ios_app_bundle_to_ipa(
    const IosIpaRepackageRequest& req,
    const RepackageProgressFn& on_progress) {
    IosIpaRepackageResult res{};
    if (req.bundle_dir.empty() || req.output_ipa_path.empty()) {
        res.error = "bundle_dir and output_ipa_path are required";
        return res;
    }

    std::error_code ec;
    const fs::path bundle_root = core::path_from_utf8(req.bundle_dir);
    if (!fs::is_directory(bundle_root, ec) || ec) {
        res.error = "Source .app bundle directory not found: " + req.bundle_dir;
        return res;
    }

    std::string app_name = req.app_dir_name.empty() ? core::path_to_utf8(bundle_root.filename()) : req.app_dir_name;
    if (app_name.empty() || app_name.find('/') != std::string::npos || app_name.find('\\') != std::string::npos) {
        res.error = "Invalid app_dir_name: " + app_name;
        return res;
    }
    if (!app_name.ends_with(".app")) app_name += ".app";

    std::unordered_map<std::string, fs::path> norm_replacements;
    for (const auto& [k, v] : req.replacements) {
        const std::string nk = normalize_rel_path(k);
        if (nk.empty() || nk.find("..") != std::string::npos) {
            res.error = "Unsafe replacement path: " + k;
            return res;
        }
        const fs::path src = core::path_from_utf8(v);
        if (!fs::is_regular_file(src, ec) || ec) {
            res.error = "Replacement file not found: " + v;
            return res;
        }
        norm_replacements[nk] = src;
    }

    if (on_progress) on_progress(2u, "Scanning installed iOS bundle");
    std::vector<std::pair<std::string, fs::path>> bundle_files;
    for (const auto& entry : fs::recursive_directory_iterator(bundle_root, ec)) {
        if (ec) {
            res.error = "Failed scanning .app bundle: " + ec.message();
            return res;
        }
        if (!entry.is_regular_file(ec) || ec) continue;
        const std::string rel = normalize_rel_path(core::path_to_generic_utf8(fs::relative(entry.path(), bundle_root, ec)));
        if (ec || rel.empty()) continue;
        if (should_strip_bundle_rel(rel)) {
            ++res.entries_stripped;
            continue;
        }
        bundle_files.emplace_back(rel, entry.path());
    }
    std::sort(bundle_files.begin(), bundle_files.end(),
              [](const auto& a, const auto& b) { return a.first < b.first; });

    const fs::path out_path = core::path_from_utf8(req.output_ipa_path);
    if (out_path.has_parent_path()) {
        fs::create_directories(out_path.parent_path(), ec);
        if (ec) {
            res.error = "Failed creating IPA output directory: " + ec.message();
            return res;
        }
    }
    const fs::path tmp_path = core::path_from_utf8(req.output_ipa_path + ".tmp");
    fs::remove(tmp_path, ec);
    ec.clear();

    StreamingZipWriter writer;
    if (!writer.open(tmp_path, &res.error)) {
        return res;
    }

    const std::string prefix = "Payload/" + app_name + "/";
    std::set<std::string> written_rel;
    const size_t total_steps = std::max<size_t>(1u, bundle_files.size() + norm_replacements.size());
    size_t done_steps = 0;
    uint32_t last_pct = 2;

    auto report_step = [&](const std::string& stage) {
        ++done_steps;
        if (!on_progress) return;
        const uint32_t pct = static_cast<uint32_t>(std::min<size_t>(95u, 5u + (done_steps * 90u) / total_steps));
        if (pct > last_pct) {
            last_pct = pct;
            on_progress(pct, stage);
        }
    };

    for (const auto& [rel, src_file] : bundle_files) {
        const std::string arc_name = prefix + rel;
        const auto rep_it = norm_replacements.find(rel);
        if (rep_it != norm_replacements.end()) {
            const bool is_exec = rel.ends_with(".dylib") || rel == req.executable_name;
            if (!writer.write_file_entry(arc_name, rep_it->second, is_exec, !should_store_uncompressed(rel), &res.error)) {
                fs::remove(tmp_path, ec);
                return res;
            }
            written_rel.insert(rel);
            ++res.files_written;
            ++res.files_replaced;
            report_step("Replacing " + rel);
            continue;
        }

        if (rel == "Info.plist" && !req.info_plist_override.empty()) {
            if (!writer.write_memory_entry(arc_name, req.info_plist_override.data(),
                                           req.info_plist_override.size(), false, true, &res.error)) {
                fs::remove(tmp_path, ec);
                return res;
            }
            written_rel.insert(rel);
            ++res.files_written;
            report_step("Writing normalized Info.plist");
            continue;
        }

        if (!req.executable_name.empty() && rel == req.executable_name) {
            std::ifstream in(src_file, std::ios::binary | std::ios::ate);
            if (!in.is_open()) {
                res.error = "Failed to open main executable: " + core::path_to_utf8(src_file);
                fs::remove(tmp_path, ec);
                return res;
            }
            const auto sz = in.tellg();
            if (sz <= 0) {
                res.error = "Empty main executable: " + core::path_to_utf8(src_file);
                fs::remove(tmp_path, ec);
                return res;
            }
            std::vector<uint8_t> macho(static_cast<size_t>(sz));
            in.seekg(0, std::ios::beg);
            if (!in.read(reinterpret_cast<char*>(macho.data()), sz)) {
                res.error = "Failed reading main executable";
                fs::remove(tmp_path, ec);
                return res;
            }
            if (req.strip_code_signature && !strip_macho_code_signature(macho, &res.error)) {
                fs::remove(tmp_path, ec);
                return res;
            }
            if (!writer.write_memory_entry(arc_name, macho.data(), macho.size(), true, true, &res.error)) {
                fs::remove(tmp_path, ec);
                return res;
            }
            written_rel.insert(rel);
            ++res.files_written;
            report_step("Packing main executable");
            continue;
        }

        const bool is_exec = rel.ends_with(".dylib");
        if (!writer.write_file_entry(arc_name, src_file, is_exec, !should_store_uncompressed(rel), &res.error)) {
            fs::remove(tmp_path, ec);
            return res;
        }
        written_rel.insert(rel);
        ++res.files_written;
        report_step("Packaging app bundle");
    }

    // Add any newly introduced replacement files (e.g. brand new first-party extension .dylib)
    std::vector<std::pair<std::string, fs::path>> new_files;
    for (const auto& [rel, src_file] : norm_replacements) {
        if (!written_rel.contains(rel)) new_files.emplace_back(rel, src_file);
    }
    std::sort(new_files.begin(), new_files.end(),
              [](const auto& a, const auto& b) { return a.first < b.first; });
    for (const auto& [rel, src_file] : new_files) {
        const std::string arc_name = prefix + rel;
        const bool is_exec = rel.ends_with(".dylib") || rel == req.executable_name;
        if (!writer.write_file_entry(arc_name, src_file, is_exec, !should_store_uncompressed(rel), &res.error)) {
            fs::remove(tmp_path, ec);
            return res;
        }
        ++res.files_written;
        ++res.files_replaced;
        report_step("Adding " + rel);
    }

    if (on_progress) on_progress(96u, "Finalizing unsigned IPA");
    if (!writer.finalize(&res.output_bytes, &res.error)) {
        fs::remove(tmp_path, ec);
        return res;
    }

    fs::remove(out_path, ec);
    ec.clear();
    fs::rename(tmp_path, out_path, ec);
    if (ec) {
        fs::remove(tmp_path, ec);
        res.error = "Failed to finalize IPA output path: " + ec.message();
        return res;
    }

    res.ok = true;
    res.output_path = core::path_to_utf8(out_path);
    if (on_progress) on_progress(100u, "Unsigned IPA ready");
    return res;
}

} // namespace ark::runtime::data
