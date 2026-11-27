#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <string>
#include <string_view>

#include "ark/core/binding_profile.hpp"

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    if (!data || size > 262144u) return 0;
    const std::string_view input(reinterpret_cast<const char*>(data), size);
    std::string err;
    const auto parsed = ark::core::BindingProfile::parse_json(input, &err);
    if (parsed.has_value()) {
        (void)parsed->matches_target("android-arm64", "arm64-v8a", parsed->build_id);
        (void)parsed->find_symbol("GameScene::init");
        (void)parsed->find_code_patch("StoryProgress.hide_locked_entries");
        (void)parsed->vtable_slot("AppDelegateSlots.ApplicationDidFinishLaunching", 0);
        (void)parsed->struct_offset("CocosNodeOffsets.Tag", 0);
        (void)parsed->data_rva("GameManagerSingletonRva", 0);

        const std::string roundtrip = parsed->to_json();
        std::string re_err;
        const auto reparsed = ark::core::BindingProfile::parse_json(roundtrip, &re_err);
        if (!reparsed.has_value()) {
            std::abort();
        }
    }
    return 0;
}
