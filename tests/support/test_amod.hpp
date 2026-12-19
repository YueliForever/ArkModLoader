#pragma once

#include <filesystem>
#include <fstream>
#include <string>
#include <utility>
#include <vector>

#include "ark/core/crc32.hpp"
#include "ark/core/crypto.hpp"
#include "ark/core/json.hpp"
#include "data/amod_package.hpp"

namespace ark::tests {

inline bool write_stored_zip_archive(const std::filesystem::path& out_path,
                              const std::vector<std::pair<std::string, std::string>>& entries) {
    auto push_u16 = [](std::string& b, uint16_t v) {
        b.push_back(static_cast<char>(v & 0xFFu));
        b.push_back(static_cast<char>((v >> 8) & 0xFFu));
    };
    auto push_u32 = [](std::string& b, uint32_t v) {
        b.push_back(static_cast<char>(v & 0xFFu));
        b.push_back(static_cast<char>((v >> 8) & 0xFFu));
        b.push_back(static_cast<char>((v >> 16) & 0xFFu));
        b.push_back(static_cast<char>((v >> 24) & 0xFFu));
    };
    std::string body;
    std::string cd;
    for (const auto& [name, content] : entries) {
        const uint32_t off = static_cast<uint32_t>(body.size());
        const uint32_t crc = core::crc32_compute(
            reinterpret_cast<const uint8_t*>(content.data()), content.size());
        const uint32_t sz = static_cast<uint32_t>(content.size());
        const uint16_t nlen = static_cast<uint16_t>(name.size());
        push_u32(body, 0x04034b50u); push_u16(body, 20u); push_u16(body, 0u); push_u16(body, 0u);
        push_u16(body, 0u); push_u16(body, 0u); push_u32(body, crc); push_u32(body, sz);
        push_u32(body, sz); push_u16(body, nlen); push_u16(body, 0u);
        body.append(name); body.append(content);
        push_u32(cd, 0x02014b50u); push_u16(cd, 20u); push_u16(cd, 20u); push_u16(cd, 0u);
        push_u16(cd, 0u); push_u16(cd, 0u); push_u16(cd, 0u); push_u32(cd, crc);
        push_u32(cd, sz); push_u32(cd, sz); push_u16(cd, nlen); push_u16(cd, 0u);
        push_u16(cd, 0u); push_u16(cd, 0u); push_u16(cd, 0u); push_u32(cd, 0u); push_u32(cd, off);
        cd.append(name);
    }
    const uint32_t cd_off = static_cast<uint32_t>(body.size());
    const uint32_t cd_sz = static_cast<uint32_t>(cd.size());
    body.append(cd);
    push_u32(body, 0x06054b50u); push_u16(body, 0u); push_u16(body, 0u);
    push_u16(body, static_cast<uint16_t>(entries.size()));
    push_u16(body, static_cast<uint16_t>(entries.size()));
    push_u32(body, cd_sz); push_u32(body, cd_off); push_u16(body, 0u);
    std::ofstream ofs(out_path, std::ios::binary | std::ios::trunc);
    if (!ofs) return false;
    ofs.write(body.data(), static_cast<std::streamsize>(body.size()));
    return ofs.good();
}

inline bool build_signed_mod_amod(const std::filesystem::path& out_path,
                           const std::string& id,
                           const std::string& version,
                           const std::string& loader_api,
                           const std::string& key_id,
                           const std::string& publisher,
                           const uint8_t seed[32],
                           const std::vector<std::pair<std::string, std::string>>& payload_files,
                           const std::vector<std::string>& perms,
                           const std::string& tamper_file = {}) {
    using namespace ark::core;
    using namespace ark::core::crypto;
    using namespace ark::runtime::data;
    uint8_t pk[32]{};
    ed25519_public_key(pk, seed);
    const std::string pub_hex = hex_encode(pk, sizeof(pk));

    json::JsonObject files_obj;
    for (const auto& [rel, content] : payload_files) {
        json::JsonObject fi;
        fi.emplace_back("size", json::JsonVal{static_cast<double>(content.size())});
        fi.emplace_back("sha256", json::JsonVal{sha256_hex(content.data(), content.size())});
        files_obj.emplace_back(rel, json::JsonVal{std::move(fi)});
    }
    json::JsonArray perms_arr;
    for (const auto& p : perms) perms_arr.emplace_back(json::JsonVal{p});

    json::JsonObject pkg_obj;
    pkg_obj.emplace_back("amod_schema", json::JsonVal{1.0});
    pkg_obj.emplace_back("id", json::JsonVal{id});
    pkg_obj.emplace_back("name", json::JsonVal{id});
    pkg_obj.emplace_back("version", json::JsonVal{version});
    pkg_obj.emplace_back("loader_api", json::JsonVal{loader_api});
    pkg_obj.emplace_back("publisher", json::JsonVal{publisher});
    pkg_obj.emplace_back("key_id", json::JsonVal{key_id});
    pkg_obj.emplace_back("permissions", json::JsonVal{std::move(perms_arr)});
    pkg_obj.emplace_back("files", json::JsonVal{std::move(files_obj)});
    const std::string pkg_raw = json::serialize(json::JsonVal{std::move(pkg_obj)});

    std::string sign_msg;
    sign_msg.append(AmodPackageVerifier::kSignatureDomainPrefix);
    sign_msg.append(pkg_raw);
    uint8_t sig[64]{};
    ed25519_sign(sig, reinterpret_cast<const uint8_t*>(sign_msg.data()), sign_msg.size(), seed);

    json::JsonObject sig_obj;
    sig_obj.emplace_back("algorithm", json::JsonVal{std::string("ed25519")});
    sig_obj.emplace_back("key_id", json::JsonVal{key_id});
    sig_obj.emplace_back("public_key", json::JsonVal{pub_hex});
    sig_obj.emplace_back("package_sha256", json::JsonVal{sha256_hex(pkg_raw.data(), pkg_raw.size())});
    sig_obj.emplace_back("signature", json::JsonVal{hex_encode(sig, sizeof(sig))});
    const std::string sig_raw = json::serialize(json::JsonVal{std::move(sig_obj)});

    auto all_entries = payload_files;
    if (!tamper_file.empty()) {
        for (auto& [rel, content] : all_entries) {
            if (rel == tamper_file) content += "/*tamper*/";
        }
    }
    all_entries.emplace_back("AMOD-META/package.json", pkg_raw);
    all_entries.emplace_back("AMOD-META/signature.json", sig_raw);
    return write_stored_zip_archive(out_path, all_entries);
}

} // namespace ark::tests
