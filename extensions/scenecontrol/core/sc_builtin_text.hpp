#pragma once

#include <string_view>

namespace ark_scenecontrol {

// Gameplay.unity TMP settings. Native widgets have their own local scale.
struct ScBuiltinText {
    float size;
    const char* font;
};

inline constexpr ScBuiltinText builtin_text(std::string_view name) noexcept {
    if (name == "title") return {45, "Saira Regular"};
    if (name == "composer") return {30, "Saira Regular"};
    if (name == "diff") return {30, "Saira Medium"};
    if (name == "scoreTitle") return {25, "Saira Medium"};
    if (name == "score") return {87, "Saira Regular"};
    if (name == "combo") return {90, "Saira Regular"};
    return {40, "default"};
}

} // namespace ark_scenecontrol
