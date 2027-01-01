#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <functional>
#include <string>
#include <string_view>

#include "ark/core/binding_profile.hpp"
#include "ark/core/hal.hpp"
#include "ark/core/rtti_resolver.hpp"
#include "ark/core/signature_resolver.hpp"
#include "game/embedded_profile_source.hpp"
#include "game/platform_bindings.hpp"
#include "game/resolved_bindings.hpp"
#include "game/targets.hpp"

namespace ark::bindings {

// Gfx::video_factory constructs a scene wrapper of type
// SpecialSceneVideoChallenge, whose vtable ends *before* these player slots.
struct VideoLayer {
    using Command = void (*)(void*);
    using Seek = void (*)(void*, float);
    using ReadTime = float (*)(void*);
    using SetRate = void (*)(void*, void*, float);
    using Init = bool (*)(void*, const char*);

    uintptr_t vtable = 0;
    uintptr_t ctor = 0;
    uintptr_t alloc = 0;
    uintptr_t autorelease = 0;
    size_t alloc_size = 0;
    size_t avplayer_offset = 0;
    Init init = nullptr;
    Command prepare = nullptr;
    Command play = nullptr;
    Command pause = nullptr;
    Seek seek = nullptr;
    ReadTime duration = nullptr;
    ReadTime current = nullptr;
    SetRate set_rate = nullptr; // iOS objc_msgSend for AVPlayer setRate:
    void* rate_selector = nullptr;

    [[nodiscard]] static VideoLayer resolve(const core::IBinaryImage& image,
                                            const core::SignatureResolver& sig,
                                            const core::RttiResolver* rtti,
                                            const ResolvedBindings& bindings,
                                            uintptr_t autorelease_fn) {
        if (!rtti || !autorelease_fn) return {};
        if (!bindings.verified_layout) return {};

        const size_t init_slot = bindings.cocos_sprite.video_layer_init_slot;
        const size_t expected_slots = bindings.cocos_sprite.video_layer_expected_slots;
        const size_t size_bytes = bindings.cocos_sprite.video_layer_alloc_size;
        const size_t av_off = bindings.cocos_sprite.video_layer_avplayer_offset;
        if (init_slot == 0 || expected_slots < init_slot + 7 || size_bytes == 0) return {};

        const auto prof = image.binding_profile();
        std::string_view rtti_name =
            prof ? prof->rtti_name("video_layer", "") : std::string_view{};
        if (rtti_name.empty()) {
            const auto* base_prof = arcaea_embedded_profile_source().baseline_profile();
            if (base_prof && is_baseline_game_build(image.build_id())) {
                rtti_name = base_prof->rtti_name("video_layer", "");
            }
        }
        if (rtti_name.empty()) return {};

        const auto* c = rtti->find_class(rtti_name);
        if (!c || c->vfunc_count() < expected_slots) return {};

        const auto ctor_addr = sig.verify_entry(GraphicsMediaSignatures::kVideoLayerCtor);
        const auto alloc_addr = sig.verify_entry(GameplayRewindSignatures::kOperatorNewPlt);
        if (!ctor_addr || !alloc_addr) return {};

        const auto text = image.text_section();
        if (!text) return {};
        for (size_t i = 0; i < 7; ++i) {
            const uintptr_t fn = c->vfuncs[init_slot + i];
            if (fn == 0 || !text->contains_vaddr(fn)) return {};
        }

        const bool ios = (av_off != 0);
        SetRate msg = nullptr;
        void* selector = nullptr;
        if (ios) {
            using Register = void* (*)(const char*);
            auto reg = reinterpret_cast<Register>(image.find_exported_symbol("sel_registerName"));
            msg = reinterpret_cast<SetRate>(image.find_exported_symbol("objc_msgSend"));
            if (!reg || !msg || !(selector = reg("setRate:"))) return {};
        }
        return {c->vtable_vaddr,
                *ctor_addr,
                *alloc_addr,
                autorelease_fn,
                size_bytes,
                av_off,
                reinterpret_cast<Init>(c->vfuncs[init_slot + 0]),
                reinterpret_cast<Command>(c->vfuncs[init_slot + 1]),
                reinterpret_cast<Command>(c->vfuncs[init_slot + 2]),
                reinterpret_cast<Command>(c->vfuncs[init_slot + 3]),
                reinterpret_cast<Seek>(c->vfuncs[init_slot + 4]),
                reinterpret_cast<ReadTime>(c->vfuncs[init_slot + 5]),
                reinterpret_cast<ReadTime>(c->vfuncs[init_slot + 6]),
                msg,
                selector};
    }

    [[nodiscard]] bool owns(void* node) const noexcept {
        return node && vtable && *static_cast<uintptr_t*>(node) == vtable;
    }

    [[nodiscard]] void* create(const std::string& path) const {
        // The Android decoder passes fopen's result directly to fileno. Never
        // hand it an unresolved virtual asset name or an empty stream.
        if (!ctor || !alloc || !autorelease || !init || !prepare || alloc_size == 0 ||
            path.empty() || path.find('\0') != std::string::npos) {
            return nullptr;
        }
        std::ifstream stream(path, std::ios::binary);
        if (!stream || stream.peek() == std::char_traits<char>::eof()) return nullptr;
        stream.close();
        const bool ios = (avplayer_offset != 0 || set_rate != nullptr);
        if (ios && (!set_rate || !rate_selector || avplayer_offset == 0)) return nullptr;
        using Callback = std::function<void(void*)>;
        if (!ios && (sizeof(Callback) != 48 || alignof(Callback) != 16)) return nullptr;
        auto* node = reinterpret_cast<void* (*)(size_t)>(alloc)(alloc_size);
        if (!node) return nullptr;
        if (ios) {
            reinterpret_cast<void (*)(void*, bool)>(ctor)(node, false);
        } else {
            // Android NDK libc++ copies the callback from x1 (+0x20 invoker).
            // Do not start a second music track (w2 = false).
            const Callback on_size = [](void*) {};
            reinterpret_cast<void (*)(void*, const Callback*, bool)>(ctor)(node, &on_size, false);
        }
        reinterpret_cast<void* (*)(void*)>(autorelease)(node);
        if (!owns(node) || !init(node, path.c_str())) return nullptr;
        prepare(node);
        return node;
    }

    // The caller supplies music time, already rate-adjusted. Never multiply
    // that time by the rate again. Android exposes seek but no rate setter.
    [[nodiscard]] bool sync(void* node, double target_ms, float rate, bool paused, bool force_seek,
                            bool first, bool was_paused, bool rate_changed, bool check_drift,
                            bool& issued_seek) const {
        issued_seek = false;
        if (!owns(node) || !std::isfinite(target_ms) || !std::isfinite(rate) || rate <= 0) return false;
        if (set_rate && avplayer_offset == 0) return false;
        const float length = duration(node);
        float seconds = static_cast<float>(std::max(0.0, target_ms) / 1000.0);
        if (!std::isfinite(seconds)) return false;
        if (std::isfinite(length) && length > 0) seconds = std::min(seconds, length);
        if (paused && (first || !was_paused)) pause(node);
        bool reposition = force_seek || (first && seconds > 0.0f);
        if (!reposition && check_drift && !paused && seconds > 0.0f) {
            const auto actual = current(node);
            // Android reports the extractor's next input PTS, often several
            // hundred ms ahead of presentation. Seeking to the previous sync
            // frame for that normal lead stalls both decode and rendering.
            const float drift = actual - seconds;
            reposition = std::isfinite(actual) && actual >= 0.0f &&
                         (set_rate ? std::fabs(drift) > 0.12f
                                   : (drift < -0.35f || drift > 0.8f));
        }
        if (reposition) {
            seek(node, seconds);
            issued_seek = true;
        }
        if (!paused && (first || was_paused)) play(node);
        if (set_rate) {
            if (avplayer_offset == 0) return false;
            void* player = nullptr;
            std::memcpy(&player, static_cast<const uint8_t*>(node) + avplayer_offset, sizeof(player));
            if (!player) return false;
            // The native update can reset AVPlayer.rate on prepare/resume.
            if (first || paused != was_paused || rate_changed || (!paused && rate != 1.0f)) {
                set_rate(player, rate_selector, paused ? 0.0f : rate);
            }
        }
        return true;
    }
};

} // namespace ark::bindings
