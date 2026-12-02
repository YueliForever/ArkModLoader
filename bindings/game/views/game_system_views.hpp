#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <optional>
#include <span>
#include <string_view>

#include "ark/core/hal.hpp"
#include "game/views/cocos_views.hpp"

namespace ark::bindings {

struct AudioConstants {
    static constexpr int kDefaultClickSfxId = 13;
};

struct LiveCatalogConstants {
    static constexpr int32_t kSongNoIndexSentinel = -5005522;
};

// The verified arm64 provider takes a libc++ vector<pair<string, int>> by value.
struct ScheduledSfxEvent {
    GameStdString path;
    int32_t time_ms;
};
static_assert(sizeof(ScheduledSfxEvent) == 32);

[[nodiscard]] inline std::span<const ScheduledSfxEvent> scheduled_sfx_events(const void* vector) noexcept {
    if (!vector) return {};
    const auto* first = detail::read_mem<const ScheduledSfxEvent*>(vector, 0);
    const auto begin = reinterpret_cast<uintptr_t>(first);
    const auto end = detail::read_mem<uintptr_t>(vector, sizeof(void*));
    if (!begin || end < begin || (end - begin) % sizeof(ScheduledSfxEvent) ||
        (end - begin) / sizeof(ScheduledSfxEvent) > 65536) return {};
    return {first, (end - begin) / sizeof(ScheduledSfxEvent)};
}

class AudioProviderView : public NativeViewBase {
public:
    using NativeViewBase::NativeViewBase;

    [[nodiscard]] void* channel_group() const noexcept {
        return read<void*>(bindings().audio.audio_provider_channel_group_offset);
    }
    [[nodiscard]] void* bgm_channel_vector_ptr() const noexcept {
        return at<uint8_t>(bindings().audio.fmod_channel_vector_offset);
    }
    [[nodiscard]] size_t bgm_slot_count() const noexcept {
        if (!ptr_) return 0;
        const auto* vec_base = read<const uint8_t*>(bindings().audio.fmod_channel_vector_offset);
        const auto* vec_end = read<const uint8_t*>(bindings().audio.fmod_channel_vector_offset + sizeof(void*));
        const size_t rec_sz = bindings().audio.fmod_channel_record_size;
        if (!vec_base || !vec_end || vec_end <= vec_base || rec_sz == 0) return 0;
        const size_t span = static_cast<size_t>(vec_end - vec_base);
        if ((span % rec_sz) != 0 || span > rec_sz * 64) return 0;
        return span / rec_sz;
    }
    [[nodiscard]] void* bgm_sound_at(size_t index) const noexcept {
        if (index >= bgm_slot_count()) return nullptr;
        const auto* vec_base = read<const uint8_t*>(bindings().audio.fmod_channel_vector_offset);
        return detail::read_mem<void*>(vec_base + index * bindings().audio.fmod_channel_record_size, 0);
    }
    [[nodiscard]] void* bgm_channel_at(size_t index) const noexcept {
        if (index >= bgm_slot_count()) return nullptr;
        const auto* vec_base = read<const uint8_t*>(bindings().audio.fmod_channel_vector_offset);
        return detail::read_mem<void*>(vec_base + index * bindings().audio.fmod_channel_record_size,
                                       bindings().audio.fmod_channel_in_record_offset);
    }
    struct ScheduledVoice {
        void* sound = nullptr;
        void* channel = nullptr;
        bool operator==(const ScheduledVoice&) const = default;
    };
    [[nodiscard]] size_t scheduled_voice_count() const noexcept {
        const auto& abi = bindings().audio;
        const auto start = abi.fmod_scheduled_voice_vector_offset;
        const auto stride = abi.fmod_scheduled_voice_record_size;
        if (!ptr_ || !start || !stride) return 0;
        const auto first = read<uintptr_t>(start);
        const auto last = read<uintptr_t>(start + sizeof(void*));
        if (!first || last < first || (last - first) % stride || (last - first) / stride > 65536) return 0;
        return (last - first) / stride;
    }
    [[nodiscard]] ScheduledVoice scheduled_voice_at(size_t index) const noexcept {
        if (index >= scheduled_voice_count()) return {};
        const auto& abi = bindings().audio;
        const auto* base = read<const uint8_t*>(abi.fmod_scheduled_voice_vector_offset);
        const auto* entry = base + index * abi.fmod_scheduled_voice_record_size;
        return {detail::read_mem<void*>(entry, abi.fmod_scheduled_voice_sound_offset),
                detail::read_mem<void*>(entry, abi.fmod_scheduled_voice_channel_offset)};
    }
    [[nodiscard]] static bool matches_schedule_code(const void* fn) noexcept {
        constexpr uint8_t prefix[] = {0xff, 0x83, 0x03, 0xd1, 0xfd, 0x7b, 0x08, 0xa9,
                                      0xfc, 0x6f, 0x09, 0xa9, 0xfa, 0x67, 0x0a, 0xa9};
        return fn && std::memcmp(fn, prefix, sizeof(prefix)) == 0;
    }
    [[nodiscard]] static bool matches_baseline_get_position_code(const void* fn_ptr,
                                                                 const ResolvedBindings& b) noexcept {
        if (!fn_ptr) return false;
        const auto* bytes = static_cast<const uint8_t*>(fn_ptr) + b.audio.fmod_get_position_code_offset;
        return std::memcmp(bytes, b.audio.fmod_get_position_code.data(), b.audio.fmod_get_position_code.size()) == 0;
    }
};

class AudioManagerView : public NativeViewBase {
public:
    using NativeViewBase::NativeViewBase;

    [[nodiscard]] AudioProviderView audio_provider() const noexcept {
        return AudioProviderView(read<void*>(bindings().audio.audio_provider_field_offset), bindings());
    }
};

class PackView : public NativeViewBase {
public:
    using NativeViewBase::NativeViewBase;

    [[nodiscard]] uint32_t ordinal() const noexcept { return read<uint32_t>(bindings().live_catalog.pack_ordinal_offset); }
    void set_ordinal(uint32_t v) const noexcept { write<uint32_t>(bindings().live_catalog.pack_ordinal_offset, v); }
    [[nodiscard]] GameStdString* id_ptr() const noexcept {
        return at<GameStdString>(bindings().live_catalog.pack_id_offset);
    }
    [[nodiscard]] std::optional<std::string_view> id_view() const noexcept {
        return detail::read_game_string_view(ptr_, bindings().live_catalog.pack_id_offset, 256);
    }
};

class SongDifficultyView : public NativeViewBase {
public:
    using NativeViewBase::NativeViewBase;

    [[nodiscard]] void* unlock_ptr() const noexcept { return read<void*>(bindings().live_catalog.diff_unlock_ptr_offset); }
    void set_unlock_ptr(void* p) const noexcept { write<void*>(bindings().live_catalog.diff_unlock_ptr_offset, p); }
    [[nodiscard]] GameStdString* bg_ptr() const noexcept {
        return at<GameStdString>(bindings().live_catalog.diff_bg_offset);
    }
    [[nodiscard]] GameStdString* bg_inverse_ptr() const noexcept {
        return at<GameStdString>(bindings().live_catalog.diff_bg_inverse_offset);
    }
    [[nodiscard]] int32_t rating_class() const noexcept {
        return read<int32_t>(bindings().live_catalog.diff_rating_class_offset);
    }
    void set_rating_class(int32_t v) const noexcept {
        write<int32_t>(bindings().live_catalog.diff_rating_class_offset, v);
    }
};

class SongView : public NativeViewBase {
public:
    using NativeViewBase::NativeViewBase;

    [[nodiscard]] GameStdString* id_ptr() const noexcept {
        return at<GameStdString>(bindings().live_catalog.song_id_offset);
    }
    [[nodiscard]] std::optional<std::string_view> id_view() const noexcept {
        return detail::read_game_string_view(ptr_, bindings().live_catalog.song_id_offset, 256);
    }
    [[nodiscard]] std::optional<std::string_view> song_select_id_view() const noexcept {
        return detail::read_game_string_view(ptr_, bindings().song_select.song_id_string_offset, 256);
    }
    [[nodiscard]] int32_t idx() const noexcept { return read<int32_t>(bindings().live_catalog.song_idx_offset); }
    void set_idx(int32_t v) const noexcept { write<int32_t>(bindings().live_catalog.song_idx_offset, v); }
    [[nodiscard]] GameStdString* bg_ptr() const noexcept {
        return at<GameStdString>(bindings().live_catalog.song_bg_offset);
    }
    [[nodiscard]] GameStdString* bg_inverse_ptr() const noexcept {
        return at<GameStdString>(bindings().live_catalog.song_bg_inverse_offset);
    }
    [[nodiscard]] PackView pack() const noexcept {
        return PackView(read<void*>(bindings().live_catalog.song_pack_ptr_offset), bindings());
    }
    void set_pack(void* p) const noexcept { write<void*>(bindings().live_catalog.song_pack_ptr_offset, p); }
    [[nodiscard]] void** diff_ptrs() const noexcept { return at<void*>(bindings().live_catalog.song_diff_ptrs_offset); }
    [[nodiscard]] uint8_t* diff_present() const noexcept {
        return at<uint8_t>(bindings().live_catalog.song_diff_present_offset);
    }
    [[nodiscard]] SongDifficultyView difficulty_at(size_t rating_class) const noexcept {
        if (!ptr_ || rating_class >= 5) return SongDifficultyView(nullptr, bindings());
        return SongDifficultyView(read<void*>(bindings().live_catalog.song_diff_ptrs_offset + rating_class * sizeof(void*)),
                                  bindings());
    }
    [[nodiscard]] bool has_difficulty(size_t rating_class) const noexcept {
        if (!ptr_ || rating_class >= 5) return false;
        return read<uint8_t>(bindings().live_catalog.song_diff_present_offset + rating_class) != 0;
    }
};

class SongDatabaseView : public NativeViewBase {
public:
    using NativeViewBase::NativeViewBase;

    [[nodiscard]] void* songs_order_vec_ptr() const noexcept {
        return at<uint8_t>(bindings().live_catalog.songs_order_vector_offset);
    }
    [[nodiscard]] void* songs_by_id_tree_ptr() const noexcept {
        return at<uint8_t>(bindings().live_catalog.songs_by_id_tree_offset);
    }
    [[nodiscard]] void* songs_by_idx_tree_ptr() const noexcept {
        return at<uint8_t>(bindings().live_catalog.songs_by_idx_tree_offset);
    }
    [[nodiscard]] void* packs_order_vec_ptr() const noexcept {
        return at<uint8_t>(bindings().live_catalog.packs_order_vector_offset);
    }
    [[nodiscard]] void* packs_by_id_tree_ptr() const noexcept {
        return at<uint8_t>(bindings().live_catalog.packs_by_id_tree_offset);
    }
    [[nodiscard]] void* favorites_by_id_tree_ptr() const noexcept {
        return at<uint8_t>(bindings().live_catalog.favorites_by_id_tree_offset);
    }
};

class SongListLayerView : public CocosNodeView {
public:
    using CocosNodeView::CocosNodeView;

    [[nodiscard]] void* state_handle() const noexcept {
        return read<void*>(bindings().live_catalog.song_list_state_handle_offset);
    }
    [[nodiscard]] PackView selected_pack() const noexcept {
        const void* handle = state_handle();
        if (!handle) return PackView(nullptr, bindings());
        const void* inner = detail::read_mem<void*>(handle, 0);
        if (!inner) return PackView(nullptr, bindings());
        return PackView(detail::read_mem<void*>(inner, bindings().live_catalog.song_list_selected_pack_offset),
                        bindings());
    }
};

class SongSelectionCellView : public CocosNodeView {
public:
    using CocosNodeView::CocosNodeView;

    [[nodiscard]] int32_t rating_class() const noexcept {
        return read<int32_t>(bindings().live_catalog.cell_rating_class_offset);
    }
    [[nodiscard]] SongView song() const noexcept {
        return SongView(read<void*>(bindings().live_catalog.cell_song_ptr_offset), bindings());
    }
    [[nodiscard]] uint8_t flag_locked() const noexcept {
        return read<uint8_t>(bindings().live_catalog.cell_flag_locked_offset);
    }
    void set_flag_locked(uint8_t v) const noexcept {
        write<uint8_t>(bindings().live_catalog.cell_flag_locked_offset, v);
    }
};

class FavoriteClosureView : public NativeViewBase {
public:
    using NativeViewBase::NativeViewBase;

    [[nodiscard]] SongSelectionCellView cell() const noexcept {
        return SongSelectionCellView(read<void*>(bindings().live_catalog.favorite_closure_cell_offset), bindings());
    }
};

class SongSelectSceneView : public CocosNodeView {
public:
    using CocosNodeView::CocosNodeView;

    [[nodiscard]] SongView selected_song() const noexcept {
        return SongView(read<void*>(bindings().song_select.selected_song_ptr_offset), bindings());
    }
    [[nodiscard]] int32_t selected_difficulty() const noexcept {
        return read<int32_t>(bindings().song_select.selected_difficulty_offset);
    }

    void select_song_vcall(void* song, int32_t diff, bool preview) const {
        if (auto fn = vslot<void (*)(void*, void*, int32_t, bool)>(bindings().song_select.select_song_slot)) {
            fn(ptr_, song, diff, preview);
        }
    }
    void song_selected_vcall(void* song, int32_t diff, int32_t mode, void* map_step, bool a, bool b) const {
        if (auto fn = vslot<void (*)(void*, void*, int32_t, int32_t, void*, bool, bool)>(
                bindings().song_select.song_selected_slot)) {
            fn(ptr_, song, diff, mode, map_step, a, b);
        }
    }
};

class ScoreManagerView : public NativeViewBase {
public:
    using NativeViewBase::NativeViewBase;

    [[nodiscard]] void* db() const noexcept { return read<void*>(bindings().online_isolation.score_manager_db_offset); }
    [[nodiscard]] void* scores_vec_ptr() const noexcept {
        return at<uint8_t>(bindings().online_isolation.score_manager_scores_vec_offset);
    }
    [[nodiscard]] void* clears_vec_ptr() const noexcept {
        return at<uint8_t>(bindings().online_isolation.score_manager_clears_vec_offset);
    }
};

class CharacterView : public NativeViewBase {
public:
    using NativeViewBase::NativeViewBase;

    static constexpr size_t kCharacterIdOffset = 0x0c;
    static constexpr size_t kCharacterAbilityOffset = 0xd0;

    [[nodiscard]] int32_t character_id() const noexcept {
        return read<int32_t>(kCharacterIdOffset);
    }
    [[nodiscard]] void* character_ability() const noexcept {
        return read<void*>(kCharacterAbilityOffset);
    }
};

class CharacterManagerView : public NativeViewBase {
public:
    using NativeViewBase::NativeViewBase;

    static constexpr size_t kCharactersBeginOffset = 0x18;
    static constexpr size_t kCharactersEndOffset = 0x20;
    static constexpr size_t kSelectedCharacterOffset = 0x58;

    [[nodiscard]] void** characters_begin() const noexcept {
        return read<void**>(kCharactersBeginOffset);
    }
    [[nodiscard]] void** characters_end() const noexcept {
        return read<void**>(kCharactersEndOffset);
    }
    [[nodiscard]] CharacterView selected_character() const noexcept {
        return CharacterView(read<void*>(kSelectedCharacterOffset), bindings());
    }
    void set_selected_character(void* ch) const noexcept {
        write<void*>(kSelectedCharacterOffset, ch);
    }
    [[nodiscard]] CharacterView find_by_id(int32_t partner_id) const noexcept {
        if (!*this || partner_id < 0) return CharacterView(nullptr, bindings());
        void** begin = characters_begin();
        void** end = characters_end();
        if (!begin || !end || end <= begin) return CharacterView(nullptr, bindings());
        const size_t count = static_cast<size_t>(end - begin);
        if (count > 512u) return CharacterView(nullptr, bindings());
        for (size_t i = 0; i < count; ++i) {
            void* ch = begin[i];
            if (!ch) continue;
            const CharacterView cv(ch, bindings());
            if (cv.character_id() == partner_id) return cv;
        }
        return CharacterView(nullptr, bindings());
    }
};

class UserDataView : public NativeViewBase {
public:
    using NativeViewBase::NativeViewBase;

    static constexpr size_t kSkillSealedOffset = 0x0c;
    static constexpr size_t kCharacterManagerOffset = 0x18;

    [[nodiscard]] bool is_skill_sealed() const noexcept {
        return read<uint8_t>(kSkillSealedOffset) != 0;
    }
    void set_skill_sealed(bool sealed) const noexcept {
        write<uint8_t>(kSkillSealedOffset, sealed ? 1u : 0u);
    }
    [[nodiscard]] CharacterManagerView character_manager() const noexcept {
        return CharacterManagerView(read<void*>(kCharacterManagerOffset), bindings());
    }
};

class GameManagerView : public NativeViewBase {
public:
    using NativeViewBase::NativeViewBase;

    static constexpr size_t kUserDataOffset = 0x78;

    [[nodiscard]] static GameManagerView from_base(uintptr_t image_base,
                                                   uintptr_t global_rva,
                                                   const ResolvedBindings& b) noexcept {
        if (image_base == 0 || global_rva == 0) return GameManagerView(nullptr, b);
        const auto* slot = reinterpret_cast<void* const*>(image_base + global_rva);
        return GameManagerView(*slot, b);
    }

    [[nodiscard]] static GameManagerView from_audio_global(uintptr_t image_base,
                                                           const ResolvedBindings& b) noexcept {
        return from_base(image_base, b.audio.game_manager_global_rva, b);
    }

    [[nodiscard]] static GameManagerView from_catalogue_global(uintptr_t image_base,
                                                               const ResolvedBindings& b) noexcept {
        return from_base(image_base, b.live_catalog.game_manager_singleton_rva, b);
    }

    [[nodiscard]] static GameManagerView from_isolation_global(uintptr_t image_base,
                                                               const ResolvedBindings& b) noexcept {
        return from_base(image_base, b.online_isolation.game_manager_singleton_rva, b);
    }

    [[nodiscard]] AudioManagerView audio_manager() const noexcept {
        return AudioManagerView(read<void*>(bindings().audio.audio_manager_field_offset), bindings());
    }
    [[nodiscard]] SongDatabaseView song_database() const noexcept {
        return SongDatabaseView(read<void*>(bindings().song_select.game_manager_song_db_offset), bindings());
    }
    [[nodiscard]] SongDatabaseView live_catalogue() const noexcept {
        return SongDatabaseView(read<void*>(bindings().live_catalog.game_manager_catalogue_offset), bindings());
    }
    [[nodiscard]] ScoreManagerView score_manager() const noexcept {
        return ScoreManagerView(read<void*>(bindings().online_isolation.game_manager_score_manager_offset), bindings());
    }
    [[nodiscard]] UserDataView user_data() const noexcept {
        return UserDataView(read<void*>(kUserDataOffset), bindings());
    }
};

class ResultDataView : public NativeViewBase {
public:
    using NativeViewBase::NativeViewBase;

    [[nodiscard]] GameStdString* song_id_ptr() const noexcept {
        return at<GameStdString>(bindings().online_isolation.result_data_song_id_offset);
    }
    [[nodiscard]] std::optional<std::string_view> song_id_view() const noexcept {
        return detail::read_game_string_view(ptr_, bindings().online_isolation.result_data_song_id_offset, 256);
    }
    [[nodiscard]] uint8_t not_saved() const noexcept {
        return read<uint8_t>(bindings().online_isolation.result_data_not_saved_offset);
    }
    void set_not_saved(uint8_t v) const noexcept {
        write<uint8_t>(bindings().online_isolation.result_data_not_saved_offset, v);
    }
};

class ResultHolderView : public NativeViewBase {
public:
    using NativeViewBase::NativeViewBase;

    [[nodiscard]] ResultDataView data() const noexcept {
        return ResultDataView(read<void*>(bindings().online_isolation.result_holder_data_offset), bindings());
    }
};

class ResultSceneView : public CocosNodeView {
public:
    using CocosNodeView::CocosNodeView;

    [[nodiscard]] ResultHolderView holder() const noexcept {
        return ResultHolderView(read<void*>(bindings().online_isolation.result_scene_holder_offset), bindings());
    }
};

class HttpRequestView : public NativeViewBase {
public:
    using NativeViewBase::NativeViewBase;

    [[nodiscard]] int32_t request_type() const noexcept {
        return read<int32_t>(bindings().http_client.request_type_offset);
    }
    [[nodiscard]] GameStdString* url_ptr() const noexcept {
        return at<GameStdString>(bindings().http_client.request_url_offset);
    }
    [[nodiscard]] std::optional<std::string_view> url_view() const noexcept {
        return detail::read_game_string_view(ptr_, bindings().http_client.request_url_offset, 4096);
    }
};

class HttpResponseView : public NativeViewBase {
public:
    using NativeViewBase::NativeViewBase;

    [[nodiscard]] HttpRequestView request() const noexcept {
        return HttpRequestView(read<void*>(bindings().http_client.response_request_offset), bindings());
    }
    [[nodiscard]] bool succeed() const noexcept {
        return read<uint8_t>(bindings().http_client.response_succeed_offset) != 0;
    }
    [[nodiscard]] int64_t response_code() const noexcept {
        return read<int64_t>(bindings().http_client.response_code_offset);
    }
};

class StoryEntryView : public NativeViewBase {
public:
    using NativeViewBase::NativeViewBase;

    [[nodiscard]] GameStdString* id_ptr() const noexcept {
        return at<GameStdString>(bindings().story.story_entry_id_offset);
    }
    [[nodiscard]] std::optional<std::string_view> id_view() const noexcept {
        return detail::read_game_string_view(ptr_, bindings().story.story_entry_id_offset, 256);
    }
};

class VNSceneView : public CocosNodeView {
public:
    using CocosNodeView::CocosNodeView;

    [[nodiscard]] void* script_ptr() const noexcept { return read<void*>(bindings().story.vn_scene_script_ptr_offset); }
    [[nodiscard]] StoryEntryView entry() const noexcept {
        return StoryEntryView(read<void*>(bindings().story.vn_scene_entry_ptr_offset), bindings());
    }
};

class VNSayCommandView : public NativeViewBase {
public:
    using NativeViewBase::NativeViewBase;

    [[nodiscard]] GameStdString* text_ptr() const noexcept {
        return at<GameStdString>(bindings().story.vn_say_text_offset);
    }
    [[nodiscard]] std::optional<std::string_view> text_view() const noexcept {
        return detail::read_game_string_view(ptr_, bindings().story.vn_say_text_offset, 8192);
    }
};

class VNPlayGameCommandView : public NativeViewBase {
public:
    using NativeViewBase::NativeViewBase;

    [[nodiscard]] GameStdString* song_id_ptr() const noexcept {
        return at<GameStdString>(bindings().story.vn_play_game_song_id_offset);
    }
    [[nodiscard]] std::optional<std::string_view> song_id_view() const noexcept {
        return detail::read_game_string_view(ptr_, bindings().story.vn_play_game_song_id_offset, 256);
    }
};

} // namespace ark::bindings
