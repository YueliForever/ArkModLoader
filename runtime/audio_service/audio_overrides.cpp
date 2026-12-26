#include "audio_service/fmod_audio_service.hpp"
#include "audio_service/audio_internal.hpp"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <string>
#include <string_view>

#include "ark/core/vfs.hpp"

namespace ark::runtime {

namespace {

bool parse_song_id_and_diff_from_path(std::string_view raw_path,
                                      std::string& out_song_id,
                                      int32_t& out_diff) {
    out_song_id.clear();
    out_diff = -1;
    if (raw_path.empty()) return false;
    std::string norm(raw_path);
    std::replace(norm.begin(), norm.end(), '\\', '/');
    size_t pos = norm.find("/songs/");
    if (pos != std::string::npos) {
        pos += 7;
    } else if (norm.starts_with("songs/")) {
        pos = 6;
    } else {
        return false;
    }
    const size_t slash = norm.find('/', pos);
    if (slash == std::string::npos || slash <= pos) return false;
    out_song_id = norm.substr(pos, slash - pos);
    const std::string_view file = std::string_view(norm).substr(slash + 1);
    if (file.size() >= 2 && file[0] >= '0' && file[0] <= '4' && file[1] == '.') {
        out_diff = static_cast<int32_t>(file[0] - '0');
    }
    return !out_song_id.empty();
}

} // namespace

uint64_t FmodAudioService::add_sfx_path_resolver(std::string_view owner_mod_id,
                                                 SfxPathResolverFn resolver,
                                                 int32_t priority) {
    if (!resolver) return 0;
    const auto caller = core::current_owner();
    if (caller &&
        caller->budget().try_reserve(core::BudgetBucket::MountsAndSubscriptions, 1) != core::BudgetRejectCode::Ok) {
        return 0;
    }
    std::lock_guard lock(sfx_resolver_mutex_);
    if (!ownership_.track(owner_mod_id, [this](std::string_view id) { unregister_mod(id); }, 400)) {
        if (caller) caller->budget().release(core::BudgetBucket::MountsAndSubscriptions, 1);
        return 0;
    }
    const uint64_t id = next_sfx_resolver_id_++;
    sfx_resolvers_.push_back(SfxResolverEntry{id, std::string(owner_mod_id), priority, core::owned_callback(std::move(resolver))});
    std::stable_sort(sfx_resolvers_.begin(), sfx_resolvers_.end(),
                     [](const SfxResolverEntry& a, const SfxResolverEntry& b) {
                         return a.priority > b.priority;
                     });
    has_sfx_resolvers_.store(true, std::memory_order_release);
    return id;
}

bool FmodAudioService::remove_sfx_path_resolver(uint64_t resolver_id) {
    if (resolver_id == 0) return false;
    std::lock_guard lock(sfx_resolver_mutex_);
    const size_t before = sfx_resolvers_.size();
    sfx_resolvers_.erase(
        std::remove_if(sfx_resolvers_.begin(), sfx_resolvers_.end(),
                       [resolver_id](const SfxResolverEntry& e) {
                           if (e.id == resolver_id && core::same_owner(e.owner)) {
                               if (e.owner) {
                                   if (auto* ledger = e.owner->budget_if_allocated()) {
                                       ledger->release(core::BudgetBucket::MountsAndSubscriptions, 1);
                                   }
                               }
                               return true;
                           }
                           return false;
                       }),
        sfx_resolvers_.end());
    has_sfx_resolvers_.store(!sfx_resolvers_.empty(), std::memory_order_release);
    return sfx_resolvers_.size() != before;
}

size_t FmodAudioService::unregister_mod(std::string_view owner_mod_id) {
    if (owner_mod_id.empty()) return 0;
    const auto caller = core::current_owner();
    size_t removed = 0;
    {
        std::lock_guard lock(sfx_resolver_mutex_);
        const size_t before = sfx_resolvers_.size();
        sfx_resolvers_.erase(
            std::remove_if(sfx_resolvers_.begin(), sfx_resolvers_.end(),
                           [owner_mod_id, &caller](const SfxResolverEntry& e) {
                               if (e.owner_mod_id == owner_mod_id && e.owner == caller) {
                                   if (e.owner) {
                                       if (auto* ledger = e.owner->budget_if_allocated()) {
                                           ledger->release(core::BudgetBucket::MountsAndSubscriptions, 1);
                                       }
                                   }
                                   return true;
                               }
                               return false;
                           }),
            sfx_resolvers_.end());
        removed += (before - sfx_resolvers_.size());
        has_sfx_resolvers_.store(!sfx_resolvers_.empty(), std::memory_order_release);

        for (auto it = preloaded_sfx_owners_.begin(); it != preloaded_sfx_owners_.end();) {
            if (caller && it->second == caller) {
                if (auto* ledger = caller->budget_if_allocated()) {
                    ledger->release(core::BudgetBucket::AudioPreloadSfx, 1);
                }
                it = preloaded_sfx_owners_.erase(it);
            } else {
                ++it;
            }
        }

        const size_t before_ovr = bgm_overrides_.size();
        bgm_overrides_.erase(
            std::remove_if(bgm_overrides_.begin(), bgm_overrides_.end(),
                           [owner_mod_id, &caller](const BgmSourceOverride& o) {
                               return o.owner_mod_id == owner_mod_id && o.owner == caller;
                           }),
            bgm_overrides_.end());
        removed += (before_ovr - bgm_overrides_.size());
    }
    {
        std::lock_guard lock(state_sub_mutex_);
        const size_t before_subs = state_subs_.size();
        for (auto& sub : state_subs_) {
            if (sub.owner_mod_id == owner_mod_id && sub.owner == caller) {
                if (sub.alive) sub.alive->store(false, std::memory_order_release);
                if (sub.owner) {
                    if (auto* ledger = sub.owner->budget_if_allocated()) {
                        ledger->release(core::BudgetBucket::MountsAndSubscriptions, 1);
                    }
                }
            }
        }
        state_subs_.erase(
            std::remove_if(state_subs_.begin(), state_subs_.end(),
                           [owner_mod_id, &caller](const AudioStateSubscriber& s) {
                               return s.owner_mod_id == owner_mod_id && s.owner == caller;
                           }),
            state_subs_.end());
        removed += (before_subs - state_subs_.size());
    }
    if (release_bgm_control(owner_mod_id)) {
        ++removed;
    }
    if (caller) {
        release_song(caller);
    }
    {
        std::lock_guard lock(fft_mutex_);
        const size_t before_fft = fft_leases_.size();
        fft_leases_.erase(
            std::remove_if(fft_leases_.begin(), fft_leases_.end(),
                           [owner_mod_id, &caller](const FftLease& l) {
                               return l.owner_mod_id == owner_mod_id &&
                                      (!caller || !l.owner || l.owner == caller);
                           }),
            fft_leases_.end());
        fft_lease_count_.store(fft_leases_.size(), std::memory_order_release);
        removed += (before_fft - fft_leases_.size());
        if (fft_leases_.empty()) {
            detach_fft_dsp_locked();
        }
    }
    removed += active_dispatcher()->retire_requests(dispatcher_owner_, owner_mod_id);
    {
        std::lock_guard lock(waveform_mutex_);
        std::erase_if(waveform_queue_, [](const auto& job) { return !job.request.live(); });
        for (auto& [id, rec] : waveform_records_) {
            if (rec.owner_mod_id == owner_mod_id && rec.owner == caller && !rec.status.terminal) {
                rec.status.state = AudioWaveformState::Cancelled;
                rec.status.terminal = true;
                rec.status.ok = false;
                rec.status.error = "owner_retired";
            }
        }
    }
    return removed;
}

std::string FmodAudioService::resolve_sfx_path(std::string_view raw_path) const {
    if (raw_path.empty()) return {};
    if (has_sfx_resolvers_.load(std::memory_order_acquire)) {
        std::vector<SfxResolverEntry> snap;
        {
            std::lock_guard lock(sfx_resolver_mutex_);
            snap = sfx_resolvers_;
        }
        std::string current(raw_path);
        for (const auto& entry : snap) {
            if (!entry.fn) continue;
            if (auto next = entry.fn(current); next && !next->empty()) {
                if (*next != current && logger_ &&
                    diag_sfx_rewrite_logs_.fetch_add(1, std::memory_order_relaxed) < 24) {
                    logger_->log(ARK_LOG_INFO, "FmodAudio",
                                 "SFX resolver (" + entry.owner_mod_id + "): '" + current + "' -> '" + *next + "'");
                }
                return std::move(*next);
            }
        }
    }
    if (auto resolved = resolve_vfs_audio_path(raw_path); !resolved.empty()) return resolved;
    return std::string(raw_path);
}

std::string FmodAudioService::resolve_vfs_audio_path(std::string_view path) const {
    if (!vfs_ || path.empty()) return {};
    constexpr std::string_view android_asset_uri = "file:///android_asset/";
    if (path.starts_with(android_asset_uri)) {
        path.remove_prefix(android_asset_uri.size());
    } else if ((path.starts_with('/') && !path.starts_with("///android_asset/")) ||
               path.find("://") != std::string_view::npos) {
        return {};
    }
    if (const auto resolved = vfs_->resolve(path); resolved && !resolved->is_virtual_alias) {
        return resolved->host_path;
    }
    return {};
}

bool FmodAudioService::register_bgm_source_override(std::string_view owner_mod_id,
                                                    std::string_view song_id, int32_t difficulty,
                                                    float rate, std::string_view host_audio_path,
                                                    std::string_view asset_revision) {
    const auto* dispatcher = dispatcher_.load(std::memory_order_acquire);
    if (sandbox_mode_.load(std::memory_order_acquire) != ARK_SANDBOX_OFFLINE ||
        (dispatcher && !dispatcher->is_main_thread())) return false;
    if (!host_audio_path.empty()) {
        const std::filesystem::path path(host_audio_path);
        std::error_code ec;
        if (!load_bgm_hook_ || !play_bgm_hook_ || !gameplay_bgm_layout_verified_ ||
            !path.is_absolute() || !std::filesystem::is_regular_file(path, ec)) return false;
    }
    return set_bgm_source_override(owner_mod_id, song_id, difficulty, rate, host_audio_path, asset_revision);
}

bool FmodAudioService::set_bgm_source_override(std::string_view owner_mod_id,
                                               std::string_view song_id,
                                               int32_t difficulty,
                                               float rate,
                                               std::string_view host_audio_path,
                                               std::string_view asset_revision) {
    const bool valid_id = !song_id.empty() && song_id.size() <= 128 &&
        song_id.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-") == std::string_view::npos;
    if (const auto& owner = core::current_owner(); owner &&
        (owner->mod_id != owner_mod_id || (!host_audio_path.empty() && !owner->permits(ARK_CAP_AUDIO_CONTROL))))
        return false;
    if (owner_mod_id.empty() || !valid_id || difficulty < -1 || difficulty > 4 ||
        !std::isfinite(rate) || rate < kMinPlaybackRate || rate > kMaxPlaybackRate) {
        return false;
    }
    const int32_t rate_millis = static_cast<int32_t>(std::lround(rate * 1000.0f));
    std::lock_guard lock(sfx_resolver_mutex_);
    if (!ownership_.track(owner_mod_id, [this](std::string_view id) { unregister_mod(id); }, 400)) return false;
    bgm_overrides_.erase(
        std::remove_if(bgm_overrides_.begin(), bgm_overrides_.end(),
                       [&](const BgmSourceOverride& o) {
                           return o.owner_mod_id == owner_mod_id && o.owner == core::current_owner() &&
                                  o.song_id == song_id &&
                                  o.difficulty == difficulty &&
                                  std::abs(o.rate_millis - rate_millis) <= 5;
                       }),
        bgm_overrides_.end());
    if (!host_audio_path.empty()) {
        bgm_overrides_.push_back(BgmSourceOverride{
            std::string(owner_mod_id),
            std::string(song_id),
            difficulty,
            rate_millis,
            std::string(host_audio_path),
            std::string(asset_revision),
        });
    }
    return true;
}

bool FmodAudioService::clear_bgm_source_override(std::string_view owner_mod_id,
                                                 std::string_view song_id,
                                                 int32_t difficulty) {
    if (owner_mod_id.empty() || song_id.empty() || difficulty < -1 || difficulty > 4) return false;
    const auto caller = core::current_owner();
    if (caller && caller->mod_id != owner_mod_id) return false;
    std::lock_guard lock(sfx_resolver_mutex_);
    const size_t before = bgm_overrides_.size();
    bgm_overrides_.erase(
        std::remove_if(bgm_overrides_.begin(), bgm_overrides_.end(),
                       [&](const BgmSourceOverride& o) {
                           return o.owner_mod_id == owner_mod_id && o.owner == caller &&
                                  o.song_id == song_id &&
                                  (difficulty < 0 || o.difficulty == difficulty);
                       }),
        bgm_overrides_.end());
    return bgm_overrides_.size() != before;
}

std::optional<std::string> FmodAudioService::find_bgm_source_override(std::string_view song_id,
                                                                      int32_t difficulty,
                                                                      float rate, float* matched_rate) const {
    if (song_id.empty() || !std::isfinite(rate)) return std::nullopt;
    const int32_t rate_millis = static_cast<int32_t>(std::lround(rate * 1000.0f));
    std::lock_guard lock(sfx_resolver_mutex_);
    const BgmSourceOverride* fallback = nullptr;
    for (auto it = bgm_overrides_.rbegin(); it != bgm_overrides_.rend(); ++it) {
        if (it->owner && !it->owner->permits(ARK_CAP_AUDIO_CONTROL)) continue;
        if (it->song_id != song_id) continue;
        if (std::abs(it->rate_millis - rate_millis) > 5) continue;
        if (it->difficulty == difficulty) {
            fallback = &(*it);
            break;
        }
        if (it->difficulty < 0 && !fallback) fallback = &(*it);
    }
    if (fallback) {
        if (matched_rate) *matched_rate = static_cast<float>(fallback->rate_millis) / 1000.0f;
        return fallback->host_audio_path;
    }
    return std::nullopt;
}

std::string FmodAudioService::resolve_bgm_override_for_path(std::string_view raw_path, float* matched_rate) const {
    std::string song_id;
    int32_t diff = -1;
    if (!parse_song_id_and_diff_from_path(raw_path, song_id, diff)) return {};
    const auto filename = raw_path.substr(raw_path.find_last_of("/\\") + 1);
    if (filename != "base.ogg" &&
        (diff < 0 || filename.size() != 5 || !filename.ends_with(".ogg"))) return {};
    const float rate = desired_song_rate_.load(std::memory_order_acquire);
    if (auto ovr = find_bgm_source_override(song_id, diff, rate, matched_rate)) {
        return *ovr;
    }
    return {};
}

} // namespace ark::runtime
