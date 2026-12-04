#pragma once

#include <string>
#include <vector>

#include "ark/core/loader.hpp"
#include "host/runtime_host.hpp"

namespace ark::android {

bool open_first_party_extension(const core::ModManifest& manifest,
                                runtime::LoadedFirstPartyExtension& out,
                                std::string& error);

class AndroidNativePlugins {
public:
    explicit AndroidNativePlugins(core::ArkLoader& loader, std::string private_files_dir = {})
        : loader_(loader), private_files_dir_(std::move(private_files_dir)) {}
    ~AndroidNativePlugins();

    AndroidNativePlugins(const AndroidNativePlugins&) = delete;
    AndroidNativePlugins& operator=(const AndroidNativePlugins&) = delete;

    bool load(const core::ModManifest& manifest, std::string& error);
    bool load_private_dcl(const core::ModManifest& manifest,
                          std::string_view staged_dcl_path,
                          std::string_view expected_sha256,
                          std::string& error);

private:
    core::ArkLoader& loader_;
    std::string private_files_dir_;
    std::vector<void*> libraries_;
};

} // namespace ark::android
