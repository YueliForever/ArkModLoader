#pragma once

/**
 * Portable `.arkpartner.zip` Data-Only Archive Exporter & Importer.
 *
 * Security invariants:
 *   - Strictly data-only archives (`partner.json`, `manifest_meta.json`, images, Spine JSON/atlas, audio).
 *   - Uses `ArkPlatformBridgeAPI::create_zip_secure` and `extract_zip_secure`.
 *   - Double-checks zero symlinks, zero forbidden script/executable extensions, zero executable binary
 *     magic headers (ELF / PE / Mach-O / Lua bytecode / WASM), and SHA-256 manifest integrity.
 *   - Never executes or enables external skill mods; returns read-only Manager consent status for
 *     all referenced skill mods.
 *
 * Compiles strictly against `sdk/c_api/` ONLY (ADR-005).
 */

#include "partner_store.hpp"
#include "ark_api.h"
#include "ark_platform_bridge_api.h"
#include "ark_runtime_services_api.h"

#include <string>
#include <string_view>

namespace ark_partners_ext {

class PartnerArchiveManager {
public:
    void bind(PartnerStore* store,
              const ArkPlatformBridgeAPI* platform,
              const ArkRuntimeServicesAPI* services);
    void unbind();

    bool export_archive(std::string_view partner_id,
                        std::string_view dst_zip_path,
                        std::string& out_report_json,
                        std::string* out_err = nullptr);

    bool import_archive(std::string_view src_zip_path,
                        std::string_view conflict_policy,
                        std::string& out_report_json,
                        std::string* out_err = nullptr);

    [[nodiscard]] static JsonValue build_mod_consent_json(const ArkRuntimeServicesAPI* services,
                                                          std::string_view mod_id);

private:
    PartnerStore* store_ = nullptr;
    const ArkPlatformBridgeAPI* platform_ = nullptr;
    const ArkRuntimeServicesAPI* services_ = nullptr;
    uint64_t staging_seq_ = 1;
};

} // namespace ark_partners_ext
