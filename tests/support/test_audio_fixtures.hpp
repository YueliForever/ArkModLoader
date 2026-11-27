#pragma once

#include "audio_service/fmod_audio_service.hpp"

namespace ark::tests {

struct MockFmodChannel {
    float default_freq = 48000.0f;
    float freq = 48000.0f;
    uint32_t pos_ms = 0;
    int paused = 0;
    int playing = 1;
    uint32_t length_ms = 142845;
    bool reject_seek = false;
};
struct MockFmodGroup { MockFmodChannel* child = nullptr; };

inline ark::runtime::FmodApiTable make_mock_fmod_api() {
    using ark::runtime::FmodApiTable;

    FmodApiTable api{};
    api.group_get_num_channels = [](void* g, int* c) -> int {
        auto* gr = static_cast<MockFmodGroup*>(g);
        *c = gr && gr->child ? 1 : 0;
        return 0;
    };
    api.group_get_channel = [](void* g, int idx, void** out) -> int {
        auto* gr = static_cast<MockFmodGroup*>(g);
        if (!gr || idx != 0 || !gr->child) return 30;
        *out = gr->child;
        return 0;
    };
    api.channel_get_frequency = [](void* c, float* hz) -> int {
        *hz = static_cast<MockFmodChannel*>(c)->freq;
        return 0;
    };
    api.channel_set_frequency = [](void* c, float hz) -> int {
        static_cast<MockFmodChannel*>(c)->freq = hz;
        return 0;
    };
    api.channel_set_position = [](void* c, uint32_t p, uint32_t) -> int {
        auto* channel = static_cast<MockFmodChannel*>(c);
        if (channel->reject_seek) return 30;
        channel->pos_ms = p;
        return 0;
    };
    api.channel_get_position = [](void* c, uint32_t* p, uint32_t) -> int {
        *p = static_cast<MockFmodChannel*>(c)->pos_ms;
        return 0;
    };
    api.channel_set_paused = [](void* c, int p) -> int {
        static_cast<MockFmodChannel*>(c)->paused = p;
        return 0;
    };
    api.channel_get_paused = [](void* c, int* p) -> int {
        *p = static_cast<MockFmodChannel*>(c)->paused;
        return 0;
    };
    api.channel_is_playing = [](void* c, int* pl) -> int {
        *pl = static_cast<MockFmodChannel*>(c)->playing;
        return 0;
    };
    api.channel_get_current_sound = [](void* c, void** s) -> int {
        *s = c;
        return 0;
    };
    api.sound_get_length = [](void* s, uint32_t* len, uint32_t) -> int {
        *len = static_cast<MockFmodChannel*>(s)->length_ms;
        return 0;
    };
    api.sound_get_defaults = [](void* s, float* freq, int* prio) -> int {
        if (freq) *freq = static_cast<MockFmodChannel*>(s)->default_freq;
        if (prio) *prio = 128;
        return 0;
    };
    return api;
}

} // namespace ark::tests
