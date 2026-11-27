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
    explicit AndroidNativePlugins(core::ArkLoader& loader) : loader_(loader) {}
    ~AndroidNativePlugins();

    AndroidNativePlugins(const AndroidNativePlugins&) = delete;
    AndroidNativePlugins& operator=(const AndroidNativePlugins&) = delete;

    bool load(const core::ModManifest& manifest, std::string& error);

private:
    core::ArkLoader& loader_;
    std::vector<void*> libraries_;
};

} // namespace ark::android
