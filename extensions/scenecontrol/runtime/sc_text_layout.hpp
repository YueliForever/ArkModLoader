#pragma once

#include "ark_graphics_post_api.h"
#include "ark_ui_tree_api.h"
#include "sc_rich_text.hpp"

namespace ark_scenecontrol_ext {

// Owned by a text controller. Keep label and decoration handles across
// value changes so a score animation doesn't churn the native scene tree.
struct ScTextLayout {
    std::vector<uint64_t> labels;
    std::vector<uint64_t> rules;
    ScRichTextDocument document;

    bool draw(const ArkModContext* ctx, const ArkGraphicsPostAPI& gfx, const ArkUiTreeAPI& ui,
              uint64_t root, const ArkRichTextDesc& text, float canvas_scale,
              float global_z, uint32_t camera_mask, const char* bold_face);
    void release(const ArkModContext* ctx, const ArkGraphicsPostAPI& gfx) noexcept;
};

} // namespace ark_scenecontrol_ext
