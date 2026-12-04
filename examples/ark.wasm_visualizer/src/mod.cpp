#include "c/ark_wasm.h"

namespace {

constexpr uint32_t kTriangleCount = 340;
ArkWasmDrawVertex vertices[kTriangleCount * 3]{};
uint64_t draw_node = 0;
uint32_t elapsed_us = 0;

ArkWasmDrawVertex point(float x, float y, uint8_t blue) {
    return {x, y, 65, 226, blue, 235, 0.0f, 0.0f};
}

} // namespace

extern "C" ARK_WASM_EXPORT("ark_frame") int32_t ark_frame(uint32_t delta_us) {
    if (draw_node == 0) {
        constexpr char id[] = "ark:main-menu/bottom-actions";
        const auto parent = ark_wasm_ui_get_by_id(id, sizeof(id) - 1);
        if (parent == 0) return 0;
        draw_node = ark_wasm_draw_create(parent);
        if (draw_node == 0) return 0;
    }

    elapsed_us += delta_us;
    const float shift = static_cast<float>((elapsed_us / 10000u) % 22u);
    for (uint32_t i = 0; i < kTriangleCount; ++i) {
        const float x = static_cast<float>(i % 34u) * 12.0f;
        const float y = 45.0f + static_cast<float>(i / 34u) * 9.0f;
        const auto blue = static_cast<uint8_t>(128u + (i % 118u));
        vertices[3u * i] = point(x, y, blue);
        vertices[3u * i + 1] = point(x + 10.0f, y, blue);
        vertices[3u * i + 2] = point(x + shift * 0.25f, y + 7.0f, blue);
    }

    const auto submitted = ark_wasm_draw_replace_triangles(draw_node, vertices, sizeof(vertices));
    if (submitted <= 0) draw_node = 0;
    return submitted;
}
