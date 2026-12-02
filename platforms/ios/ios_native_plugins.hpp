#pragma once

#include <string>
#include <vector>

#include "ark/core/loader.hpp"
#include "host/runtime_host.hpp"

namespace ark::ios {

bool open_first_party_extension_ios(const core::ModManifest& manifest,
                                    runtime::LoadedFirstPartyExtension& out,
                                    std::string& error);

class IosNativePlugins {
public:
    explicit IosNativePlugins(core::ArkLoader& loader) : loader_(loader) {}
    ~IosNativePlugins();

    IosNativePlugins(const IosNativePlugins&) = delete;
    IosNativePlugins& operator=(const IosNativePlugins&) = delete;

    bool load(const core::ModManifest& manifest, std::string& error);

private:
    core::ArkLoader& loader_;
    std::vector<void*> libraries_;
};

} // namespace ark::ios
