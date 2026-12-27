#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <functional>
#include <string>

#include "ark/core/hal.hpp"
#include "ark/core/rtti_resolver.hpp"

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
                                            const core::RttiResolver* rtti,
                                            uintptr_t autorelease_fn) {
        struct Profile {
            const char* id;
            uintptr_t ctor, alloc;
            uint64_t alloc_signature;
            std::array<uintptr_t, 8> slots;
            bool ios;
        };
        static constexpr Profile profiles[] = {
            {"831159a0f34cdb35295c9c190968ac75686ed23c", 0x911efc, 0x1b05b60, 0xf9408a11b0000990ULL,
             {0x1065ed4, 0xbc473c, 0x1637b28, 0x1233ff0, 0x80a94c, 0xa454f8, 0x17ce478, 0xc79248}, false},
            {"bddf738970cd6fb180628876195edd550cf1f763", 0xaf8bdc, 0x1af3d40, 0xf944d21190000990ULL,
             {0xe32d70, 0x101b670, 0xe75510, 0xce2e68, 0x1787214, 0x848bc0, 0xd1b9c4, 0x103bf78}, false},
            {"e0598f23b9ad36739b2f86feeeea682a", 0x875bd8, 0x120bcf4, 0xf9422610d0001f50ULL,
             {0x875bdc, 0x8762e8, 0x875f54, 0x875f64, 0x8765c0, 0x876778, 0x876728, 0x875f70}, true},
        };
        if (!rtti || !image.supports_native_game_abi() || !autorelease_fn) return {};
        const auto id = image.build_id();
        const auto base = image.base_address();
        const auto text = image.text_section();
        const auto plt = image.plt_section();
        const auto matches = [&](uintptr_t rva, uint64_t expected) {
            const uintptr_t address = base + rva;
            for (auto* section : {&text, &plt}) {
                if (!*section || !(*section)->contains_vaddr(address + 7)) continue;
                auto* ptr = (*section)->vaddr_to_ptr(address);
                if (ptr && std::memcmp(ptr, &expected, sizeof(expected)) == 0) return true;
            }
            return false;
        };
        for (const auto& p : profiles) {
            if (id != p.id) continue;
            const auto* c = rtti->find_class(p.ios ? "15CCVideoLayerIOS" : "19CCVideoLayerAndroid");
            if (!c || c->vfunc_count() < 200 || !matches(p.alloc, p.alloc_signature) ||
                !matches(p.ctor, p.ios ? 0xd10343ff17ffffc4ULL : 0xa9047bfdd10203ffULL)) return {};
            for (size_t i = 0; i < p.slots.size(); ++i) {
                if (c->vfuncs[192 + i] != base + p.slots[i]) return {};
            }
            SetRate msg = nullptr;
            void* selector = nullptr;
            if (p.ios) {
                using Register = void* (*)(const char*);
                auto reg = reinterpret_cast<Register>(image.find_exported_symbol("sel_registerName"));
                msg = reinterpret_cast<SetRate>(image.find_exported_symbol("objc_msgSend"));
                if (!reg || !msg || !(selector = reg("setRate:"))) return {};
            }
            return {c->vtable_vaddr, base + p.ctor, base + p.alloc, autorelease_fn,
                    reinterpret_cast<Init>(c->vfuncs[192]), reinterpret_cast<Command>(c->vfuncs[193]),
                    reinterpret_cast<Command>(c->vfuncs[194]), reinterpret_cast<Command>(c->vfuncs[195]),
                    reinterpret_cast<Seek>(c->vfuncs[196]), reinterpret_cast<ReadTime>(c->vfuncs[197]),
                    reinterpret_cast<ReadTime>(c->vfuncs[198]),
                    msg, selector};
        }
        return {};
    }

    [[nodiscard]] bool owns(void* node) const noexcept {
        return node && vtable && *static_cast<uintptr_t*>(node) == vtable;
    }

    [[nodiscard]] void* create(const std::string& path) const {
        // The Android decoder passes fopen's result directly to fileno. Never
        // hand it an unresolved virtual asset name or an empty stream.
        if (!ctor || path.empty() || path.find('\0') != std::string::npos) return nullptr;
        std::ifstream stream(path, std::ios::binary);
        if (!stream || stream.peek() == std::char_traits<char>::eof()) return nullptr;
        stream.close();
        const bool ios = set_rate != nullptr;
        using Callback = std::function<void(void*)>;
        if (!ios && (sizeof(Callback) != 48 || alignof(Callback) != 16)) return nullptr;
        auto* node = reinterpret_cast<void* (*)(size_t)>(alloc)(ios ? 0x4f0 : 0x560);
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
        const float length = duration(node);
        float seconds = static_cast<float>(std::max(0.0, target_ms) / 1000.0);
        if (!std::isfinite(seconds)) return false;
        if (std::isfinite(length) && length > 0) seconds = std::min(seconds, length);
        if (paused && (first || !was_paused)) pause(node);
        bool reposition = force_seek || (first && seconds > 0.0f);
        if (!reposition && check_drift && !paused) {
            const auto actual = current(node);
            reposition = std::isfinite(actual) && std::fabs(actual - seconds) > 0.12f;
        }
        if (reposition) {
            seek(node, seconds);
            issued_seek = true;
        }
        if (!paused && (first || was_paused)) play(node);
        if (set_rate) {
            void* player = nullptr;
            std::memcpy(&player, static_cast<const uint8_t*>(node) + 0x490, sizeof(player));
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
