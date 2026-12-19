#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <string_view>

namespace ark::runtime {

struct PlatformKeyEvent {
    int32_t key_code = 0;
    std::string key_name;
    int32_t action = 0; /* 0=down, 1=up, 2=repeat */
    bool ctrl = false;
    bool shift = false;
    bool alt = false;
};

/**
 * Narrow Pure-Virtual Service Port for Window-Level Input Blocking & Key Forwarding (`platform_bridge`).
 */
class IPlatformInputPort {
public:
    static constexpr std::string_view kPortName = "IPlatformInputPort";

    using KeyEventHandler = std::function<bool(const PlatformKeyEvent& ev)>;

    virtual ~IPlatformInputPort() = default;

    [[nodiscard]] virtual int window_focus() const noexcept { return -1; }
    [[nodiscard]] virtual bool has_pending_dialog() const { return false; }
    virtual bool set_window_input_block(bool block_touch, bool block_back_key, bool block_keyboard) = 0;
    virtual void set_key_event_handler(KeyEventHandler handler) = 0;

    [[nodiscard]] static constexpr bool is_protected_system_key(int32_t android_key_code) noexcept {
        switch (android_key_code) {
            case 24:  /* KEYCODE_VOLUME_UP */
            case 25:  /* KEYCODE_VOLUME_DOWN */
            case 26:  /* KEYCODE_POWER */
            case 27:  /* KEYCODE_CAMERA */
            case 79:  /* KEYCODE_HEADSETHOOK */
            case 164: /* KEYCODE_VOLUME_MUTE */
                return true;
            default:
                return false;
        }
    }
};

} // namespace ark::runtime
