#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "ui_service/ui_bridge_port.hpp"

namespace ark::runtime {

struct CsbPatchOp {
    std::string path; /* Relative path from CSB root ("" or "." = root itself) */
    std::optional<bool> visible;
    std::optional<float> x;
    std::optional<float> y;
    std::optional<float> offset_x;
    std::optional<float> offset_y;
    std::optional<float> scale_x;
    std::optional<float> scale_y;
    std::optional<float> rotation;
    std::optional<float> skew_x;
    std::optional<float> skew_y;
    std::optional<float> anchor_x;
    std::optional<float> anchor_y;
    std::optional<float> width;
    std::optional<float> height;
    std::optional<uint8_t> opacity;
    std::optional<Color3u8> color;
    std::optional<int32_t> z_order;
    std::optional<int32_t> tag;
    std::optional<std::string> rename;
    std::optional<std::string> text;
    std::optional<std::string> texture;
    std::optional<bool> widget_enabled;
    std::optional<bool> touch_enabled;
    std::optional<bool> clipping;
    bool remove = false;
};

/**
 * Narrow Pure-Virtual Service Port for Declarative `.csb` Load Patching (`ui_bridge`).
 */
class IUiTreePort {
public:
    static constexpr std::string_view kPortName = "IUiTreePort";

    virtual ~IUiTreePort() = default;

    virtual uint64_t register_declarative_csb_patch(std::string_view mod_id,
                                                    std::string_view path_pattern,
                                                    int32_t priority,
                                                    std::vector<CsbPatchOp> ops) = 0;
    virtual bool unregister_csb_patch(std::string_view mod_id, uint64_t handle) = 0;
};

} // namespace ark::runtime
