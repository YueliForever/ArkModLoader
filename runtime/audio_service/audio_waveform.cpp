#include "audio_service/fmod_audio_service.hpp"
#include "audio_service/audio_internal.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "ark/core/fs_utf8.hpp"
#include "game/views.hpp"

namespace ark::runtime {

namespace {

using namespace audio_detail;

constexpr uint64_t kWaveformMaxWavBytes = 64ull * 1024ull * 1024ull;

size_t estimate_waveform_bytes(const std::string& key, const WaveformResult& res) noexcept {
    return key.capacity() + res.bins.size() * sizeof(float) + res.error.capacity() + sizeof(WaveformResult) + 64u;
}

uint64_t fnv1a_bytes(uint64_t seed, const uint8_t* data, size_t len) noexcept {
    uint64_t h = seed;
    for (size_t i = 0; i < len; ++i) {
        h ^= static_cast<uint64_t>(data[i]);
        h *= 1099511628211ull;
    }
    return h;
}

bool decode_wav_waveform(const WaveformRequest& req, const AsyncRequest& request, WaveformResult& out) {
    const auto fspath = core::path_from_utf8(req.resolved_path);
    std::error_code ec;
    const auto fsize = std::filesystem::file_size(fspath, ec);
    if (!ec && fsize > kWaveformMaxWavBytes) {
        out.error = "WAV file exceeds waveform size budget";
        return false;
    }
    std::ifstream in(fspath, std::ios::binary);
    if (!in) {
        out.error = "Unable to open audio file: " + req.resolved_path;
        return false;
    }
    uint8_t riff[12]{};
    if (!in.read(reinterpret_cast<char*>(riff), 12)) {
        out.error = "Audio file too small";
        return false;
    }
    if (std::memcmp(riff, "RIFF", 4) != 0 || std::memcmp(riff + 8, "WAVE", 4) != 0) {
        return false; /* Not a WAV container; let caller fall back to FMOD decoder */
    }

    uint16_t audio_format = 0;
    uint16_t channels = 0;
    uint32_t sample_rate = 0;
    uint16_t bits_per_sample = 0;
    std::streampos data_pos = 0;
    uint32_t data_size = 0;
    bool have_fmt = false;
    bool have_data = false;

    while (in && (!have_fmt || !have_data)) {
        if (!request.live()) return false;
        uint8_t hdr[8]{};
        if (!in.read(reinterpret_cast<char*>(hdr), 8)) break;
        const uint32_t chunk_sz = read_u32_le(hdr + 4);
        if (std::memcmp(hdr, "fmt ", 4) == 0 && chunk_sz >= 16) {
            std::vector<uint8_t> fmt(std::min<uint32_t>(chunk_sz, 64u));
            if (!in.read(reinterpret_cast<char*>(fmt.data()), static_cast<std::streamsize>(fmt.size()))) break;
            if (chunk_sz > fmt.size()) {
                in.seekg(static_cast<std::streamoff>(chunk_sz - fmt.size()), std::ios::cur);
            }
            audio_format = read_u16_le(fmt.data() + 0);
            channels = read_u16_le(fmt.data() + 2);
            sample_rate = read_u32_le(fmt.data() + 4);
            bits_per_sample = read_u16_le(fmt.data() + 14);
            have_fmt = true;
        } else if (std::memcmp(hdr, "data", 4) == 0) {
            data_pos = in.tellg();
            data_size = chunk_sz;
            have_data = true;
            break;
        } else {
            in.seekg(static_cast<std::streamoff>(chunk_sz + (chunk_sz & 1u)), std::ios::cur);
        }
    }

    if (!have_fmt || !have_data || channels == 0 || channels > 16 || sample_rate == 0 ||
        (audio_format != 1 && audio_format != 3)) {
        out.error = "Unsupported WAV format (requires PCM or IEEE Float)";
        return false;
    }
    const uint32_t bytes_per_sample = bits_per_sample / 8u;
    if (bytes_per_sample == 0 || bytes_per_sample > 4u || (bits_per_sample % 8u) != 0) {
        out.error = "Unsupported WAV bit depth";
        return false;
    }
    const uint32_t frame_bytes = bytes_per_sample * channels;
    const uint64_t total_frames = data_size / frame_bytes;
    if (total_frames == 0) {
        out.error = "Empty WAV data chunk";
        return false;
    }

    const int32_t duration_ms = static_cast<int32_t>(
        std::min<uint64_t>((total_frames * 1000ull) / sample_rate, static_cast<uint64_t>(INT32_MAX)));
    const int32_t bin_count = std::clamp(req.bins, 16, 4096);
    const int32_t start_ms = std::clamp(req.start_ms, 0, duration_ms);
    const int32_t end_ms = (req.end_ms >= 0) ? std::clamp(req.end_ms, start_ms, duration_ms) : duration_ms;
    const uint64_t start_frame = std::min<uint64_t>((static_cast<uint64_t>(start_ms) * sample_rate) / 1000ull, total_frames);
    uint64_t end_frame = std::min<uint64_t>((static_cast<uint64_t>(end_ms) * sample_rate) / 1000ull, total_frames);
    if (end_frame <= start_frame) end_frame = total_frames;
    const uint64_t range_frames = std::max<uint64_t>(1ull, end_frame - start_frame);

    in.seekg(data_pos + static_cast<std::streamoff>(start_frame * frame_bytes), std::ios::beg);

    std::vector<double> accum(static_cast<size_t>(bin_count), 0.0);
    std::vector<uint64_t> counts(static_cast<size_t>(bin_count), 0ull);
    constexpr size_t kChunkFrames = 4096u;
    std::vector<uint8_t> buf(kChunkFrames * frame_bytes);

    uint64_t frames_read = 0;
    while (frames_read < range_frames) {
        if (!request.live()) return false;
        const uint64_t want = std::min<uint64_t>(kChunkFrames, range_frames - frames_read);
        in.read(reinterpret_cast<char*>(buf.data()), static_cast<std::streamsize>(want * frame_bytes));
        const auto got_bytes = static_cast<size_t>(in.gcount());
        const uint64_t got_frames = got_bytes / frame_bytes;
        if (got_frames == 0) break;

        for (uint64_t f = 0; f < got_frames; ++f) {
            const uint8_t* fp = buf.data() + static_cast<size_t>(f * frame_bytes);
            double frame_amp = 0.0;
            for (uint16_t c = 0; c < channels; ++c) {
                const uint8_t* sp = fp + static_cast<size_t>(c * bytes_per_sample);
                double s = 0.0;
                if (audio_format == 3 && bytes_per_sample == 4u) {
                    float fv = 0.0f;
                    std::memcpy(&fv, sp, sizeof(float));
                    s = std::isfinite(fv) ? std::clamp(static_cast<double>(fv), -1.0, 1.0) : 0.0;
                } else if (bytes_per_sample == 2u) {
                    const auto v = static_cast<int16_t>(read_u16_le(sp));
                    s = static_cast<double>(v) / 32768.0;
                } else if (bytes_per_sample == 1u) {
                    s = (static_cast<double>(sp[0]) - 128.0) / 128.0;
                } else if (bytes_per_sample == 3u) {
                    int32_t v = static_cast<int32_t>(sp[0]) | (static_cast<int32_t>(sp[1]) << 8) |
                                (static_cast<int32_t>(sp[2]) << 16);
                    if (v & 0x800000) v |= ~0xFFFFFF;
                    s = static_cast<double>(v) / 8388608.0;
                } else {
                    const auto v = static_cast<int32_t>(read_u32_le(sp));
                    s = static_cast<double>(v) / 2147483648.0;
                }
                const double a = std::fabs(s);
                if (req.rms_mode) frame_amp += a * a;
                else if (a > frame_amp) frame_amp = a;
            }
            if (req.rms_mode) frame_amp /= static_cast<double>(channels);
            const uint64_t idx_frame = frames_read + f;
            const size_t bidx = std::min<size_t>(
                static_cast<size_t>((idx_frame * static_cast<uint64_t>(bin_count)) / range_frames),
                static_cast<size_t>(bin_count - 1));
            if (req.rms_mode) {
                accum[bidx] += frame_amp;
                counts[bidx] += 1u;
            } else if (frame_amp > accum[bidx]) {
                accum[bidx] = frame_amp;
            }
        }
        frames_read += got_frames;
    }

    if (frames_read != range_frames) {
        out.error = "Incomplete WAV sample data";
        return false;
    }
    out.bins.resize(static_cast<size_t>(bin_count), 0.0f);
    double max_val = 0.0;
    for (int32_t i = 0; i < bin_count; ++i) {
        const size_t idx = static_cast<size_t>(i);
        const double v = req.rms_mode
            ? (counts[idx] > 0 ? std::sqrt(accum[idx] / static_cast<double>(counts[idx])) : 0.0)
            : accum[idx];
        out.bins[idx] = static_cast<float>(std::clamp(v, 0.0, 1.0));
        if (v > max_val) max_val = v;
    }
    if (max_val > 1e-6 && max_val < 0.999) {
        const float inv = static_cast<float>(1.0 / max_val);
        for (float& b : out.bins) b = std::clamp(b * inv, 0.0f, 1.0f);
    }
    out.ok = true;
    out.duration_ms = duration_ms;
    out.sample_rate = static_cast<int32_t>(sample_rate);
    out.channels = channels;
    return true;
}

} // namespace

std::string FmodAudioService::compute_waveform_file_fingerprint(const std::string& resolved_path) {
    if (resolved_path.empty()) return "empty";
    const auto p = core::path_from_utf8(resolved_path);
    std::error_code ec;
    const auto st = std::filesystem::status(p, ec);
    if (ec || !std::filesystem::is_regular_file(st)) return "virtual";
    const auto fsize = std::filesystem::file_size(p, ec);
    if (ec) return "virtual";
    const auto mtime = std::filesystem::last_write_time(p, ec);
    const int64_t ticks = ec ? 0 : static_cast<int64_t>(mtime.time_since_epoch().count());
    uint64_t content_hash = 14695981039346656037ull;
    std::ifstream ifs(p, std::ios::binary);
    if (ifs) {
        std::array<uint8_t, 64> sample{};
        ifs.read(reinterpret_cast<char*>(sample.data()), static_cast<std::streamsize>(sample.size()));
        const auto n1 = static_cast<size_t>(ifs.gcount());
        content_hash = fnv1a_bytes(content_hash, sample.data(), n1);
        if (fsize > sample.size()) {
            ifs.clear();
            ifs.seekg(static_cast<std::streamoff>(fsize - sample.size()), std::ios::beg);
            ifs.read(reinterpret_cast<char*>(sample.data()), static_cast<std::streamsize>(sample.size()));
            const auto n2 = static_cast<size_t>(ifs.gcount());
            content_hash = fnv1a_bytes(content_hash, sample.data(), n2);
        }
    }
    char buf[96]{};
    std::snprintf(buf, sizeof(buf), "%llu:%lld:%016llx",
                  static_cast<unsigned long long>(fsize),
                  static_cast<long long>(ticks),
                  static_cast<unsigned long long>(content_hash));
    return std::string(buf);
}

std::string FmodAudioService::build_waveform_cache_key(const WaveformRequest& req,
                                                       const std::string& file_fingerprint) {
    const std::string& base = req.cache_key_hint.empty() ? req.resolved_path : req.cache_key_hint;
    std::string out = base;
    if (!req.asset_revision.empty()) {
        out += "|asset=" + req.asset_revision;
    }
    out += "|rev=" + file_fingerprint + "|" + std::to_string(std::clamp(req.bins, 16, 4096)) + "|" +
           (req.rms_mode ? "rms" : "peak") + "|" + std::to_string(req.start_ms) + ":" +
           std::to_string(req.end_ms);
    return out;
}

std::optional<WaveformResult> FmodAudioService::lookup_waveform_cache(const std::string& key) {
    std::lock_guard lock(waveform_mutex_);
    auto it = waveform_cache_idx_.find(key);
    if (it == waveform_cache_idx_.end()) return std::nullopt;
    waveform_lru_.splice(waveform_lru_.begin(), waveform_lru_, it->second);
    WaveformResult hit = it->second->result;
    hit.cache_hit = true;
    return hit;
}

void FmodAudioService::release_waveform_entry_budget_locked(WaveformCacheEntry& entry) noexcept {
    if (entry.owner && entry.reserved_bytes > 0) {
        if (auto* ledger = entry.owner->budget_if_allocated()) {
            ledger->release(core::BudgetBucket::AudioWaveformBytes, entry.reserved_bytes);
            ledger->release(core::BudgetBucket::AudioWaveformItems, 1);
        }
    }
    entry.reserved_bytes = 0;
    entry.owner.reset();
}

void FmodAudioService::store_waveform_cache(const std::string& key,
                                            const WaveformResult& res,
                                            std::string_view song_id,
                                            std::string_view asset_revision,
                                            core::OwnerToken owner) {
    if (!res.ok) return;
    const size_t entry_bytes = estimate_waveform_bytes(key, res);
    if (entry_bytes > kWaveformMaxCacheBytes) return;
    std::lock_guard lock(waveform_mutex_);
    auto it = waveform_cache_idx_.find(key);
    if (it != waveform_cache_idx_.end()) {
        const size_t old_bytes = estimate_waveform_bytes(it->second->key, it->second->result);
        waveform_cache_bytes_ = (waveform_cache_bytes_ >= old_bytes) ? (waveform_cache_bytes_ - old_bytes) : 0u;
        release_waveform_entry_budget_locked(*it->second);
        it->second->song_id.assign(song_id);
        it->second->asset_revision.assign(asset_revision);
        it->second->result = res;
        it->second->result.cache_hit = false;
        if (owner) {
            if (owner->budget().try_reserve(core::BudgetBucket::AudioWaveformItems, 1) == core::BudgetRejectCode::Ok) {
                if (owner->budget().try_reserve(core::BudgetBucket::AudioWaveformBytes, entry_bytes) ==
                    core::BudgetRejectCode::Ok) {
                    it->second->owner = owner;
                    it->second->reserved_bytes = entry_bytes;
                } else {
                    owner->budget().release(core::BudgetBucket::AudioWaveformItems, 1);
                }
            }
        }
        waveform_cache_bytes_ += entry_bytes;
        waveform_lru_.splice(waveform_lru_.begin(), waveform_lru_, it->second);
    } else {
        if (owner) {
            // Reclaim oldest entries owned by this instance before admitting new cached waveforms.
            while (owner->budget().try_reserve(core::BudgetBucket::AudioWaveformItems, 1) !=
                   core::BudgetRejectCode::Ok) {
                auto victim = waveform_lru_.end();
                for (auto lit = waveform_lru_.rbegin(); lit != waveform_lru_.rend(); ++lit) {
                    if (lit->owner == owner) {
                        victim = std::next(lit).base();
                        break;
                    }
                }
                if (victim == waveform_lru_.end()) return;
                const size_t vb = estimate_waveform_bytes(victim->key, victim->result);
                waveform_cache_bytes_ = (waveform_cache_bytes_ >= vb) ? (waveform_cache_bytes_ - vb) : 0u;
                release_waveform_entry_budget_locked(*victim);
                waveform_cache_idx_.erase(victim->key);
                waveform_lru_.erase(victim);
            }
            while (owner->budget().try_reserve(core::BudgetBucket::AudioWaveformBytes, entry_bytes) !=
                   core::BudgetRejectCode::Ok) {
                auto victim = waveform_lru_.end();
                for (auto lit = waveform_lru_.rbegin(); lit != waveform_lru_.rend(); ++lit) {
                    if (lit->owner == owner) {
                        victim = std::next(lit).base();
                        break;
                    }
                }
                if (victim == waveform_lru_.end()) {
                    owner->budget().release(core::BudgetBucket::AudioWaveformItems, 1);
                    return;
                }
                const size_t vb = estimate_waveform_bytes(victim->key, victim->result);
                waveform_cache_bytes_ = (waveform_cache_bytes_ >= vb) ? (waveform_cache_bytes_ - vb) : 0u;
                release_waveform_entry_budget_locked(*victim);
                waveform_cache_idx_.erase(victim->key);
                waveform_lru_.erase(victim);
            }
        }
        WaveformCacheEntry entry;
        entry.key = key;
        entry.song_id.assign(song_id);
        entry.asset_revision.assign(asset_revision);
        entry.result = res;
        entry.result.cache_hit = false;
        if (owner) {
            entry.owner = std::move(owner);
            entry.reserved_bytes = entry_bytes;
        }
        waveform_lru_.push_front(std::move(entry));
        waveform_cache_idx_[key] = waveform_lru_.begin();
        waveform_cache_bytes_ += entry_bytes;
    }
    if (waveform_cache_bytes_ > waveform_cache_peak_bytes_) {
        waveform_cache_peak_bytes_ = waveform_cache_bytes_;
    }
    while (waveform_lru_.size() > kWaveformLruCapacity ||
           (waveform_cache_bytes_ > kWaveformMaxCacheBytes && waveform_lru_.size() > 1u)) {
        auto& back = waveform_lru_.back();
        const size_t b = estimate_waveform_bytes(back.key, back.result);
        waveform_cache_bytes_ = (waveform_cache_bytes_ >= b) ? (waveform_cache_bytes_ - b) : 0u;
        release_waveform_entry_budget_locked(back);
        waveform_cache_idx_.erase(back.key);
        waveform_lru_.pop_back();
    }
}

size_t FmodAudioService::invalidate_song_caches(
    const std::vector<std::string>& song_ids,
    uint64_t /*catalog_revision*/,
    const std::map<std::string, std::string>& song_asset_revisions) {
    std::unordered_set<std::string> targets(song_ids.begin(), song_ids.end());
    const bool invalidate_all = targets.empty();
    size_t evicted = 0;

    // 1. Evict stale waveform LRU entries matching affected songs / superseded asset revisions
    {
        std::lock_guard lock(waveform_mutex_);
        for (auto it = waveform_lru_.begin(); it != waveform_lru_.end();) {
            bool match = false;
            std::string matched_sid = it->song_id;
            if (matched_sid.empty()) {
                const size_t colon = it->key.find(':');
                if (colon != std::string::npos && colon > 0 && colon <= 128) {
                    matched_sid = it->key.substr(0, colon);
                }
            }
            if (invalidate_all) {
                match = true;
            } else if (!matched_sid.empty() && targets.contains(matched_sid)) {
                auto rit = song_asset_revisions.find(matched_sid);
                if (rit == song_asset_revisions.end() || rit->second.empty() ||
                    it->asset_revision.empty() || it->asset_revision != rit->second) {
                    match = true;
                }
            }
            if (match) {
                const size_t b = estimate_waveform_bytes(it->key, it->result);
                waveform_cache_bytes_ = (waveform_cache_bytes_ >= b) ? (waveform_cache_bytes_ - b) : 0u;
                release_waveform_entry_budget_locked(*it);
                waveform_cache_idx_.erase(it->key);
                it = waveform_lru_.erase(it);
                ++evicted;
            } else {
                ++it;
            }
        }
    }

    // 2. Evict stale BGM source overrides whose song changed revision or was retired
    {
        std::lock_guard lock(sfx_resolver_mutex_);
        const size_t before = bgm_overrides_.size();
        bgm_overrides_.erase(
            std::remove_if(bgm_overrides_.begin(), bgm_overrides_.end(),
                           [&](const BgmSourceOverride& o) {
                               if (!invalidate_all && !targets.contains(o.song_id)) return false;
                               auto rit = song_asset_revisions.find(o.song_id);
                               if (rit != song_asset_revisions.end() && !rit->second.empty() &&
                                   !o.asset_revision.empty() && o.asset_revision == rit->second) {
                                   return false;
                               }
                               return true;
                           }),
            bgm_overrides_.end());
        evicted += (before - bgm_overrides_.size());
    }
    return evicted;
}

size_t FmodAudioService::waveform_cache_size() const {
    std::lock_guard lock(waveform_mutex_);
    return waveform_lru_.size();
}

size_t FmodAudioService::waveform_cache_bytes() const {
    std::lock_guard lock(waveform_mutex_);
    return waveform_cache_bytes_;
}

void FmodAudioService::record_waveform_state_locked(uint64_t id, AudioWaveformState state,
                                                    const WaveformResult* res,
                                                    std::string_view error) {
    auto it = waveform_records_.find(id);
    if (it == waveform_records_.end()) return;
    if (it->second.status.terminal) return; // Single terminal state!
    it->second.status.state = state;
    const bool is_term = (state == AudioWaveformState::Succeeded || state == AudioWaveformState::Failed ||
                          state == AudioWaveformState::Cancelled || state == AudioWaveformState::TimedOut);
    it->second.status.terminal = is_term;
    if (res) {
        it->second.status.ok = res->ok;
        it->second.status.cache_hit = res->cache_hit;
        it->second.status.duration_ms = res->duration_ms;
        if (!res->error.empty()) it->second.status.error = res->error;
    } else if (!error.empty()) {
        it->second.status.error.assign(error);
    }
    if (is_term) {
        it->second.request = {};
    }
}

void* FmodAudioService::waveform_system() const {
    auto* disp = dispatcher_.load(std::memory_order_acquire);
    if (!disp || !disp->is_main_thread() || !api_.channel_get_system_object ||
        !api_.system_create_sound || !api_.sound_get_format || !api_.sound_read_data ||
        !api_.sound_release || !api_.sound_get_length) return nullptr;
    void* ch = cached_channel_.load(std::memory_order_acquire);
    if (!ch && gameplay_bgm_layout_verified_) {
        if (void* prov = resolve_audio_provider()) {
            ch = bindings::AudioProviderView(prov, bindings_.get()).bgm_channel_at(0);
        }
    }
    void* system = nullptr;
    return ch && api_.channel_get_system_object(ch, &system) == 0 ? system : nullptr;
}

bool FmodAudioService::decode_waveform_via_fmod(const PendingWaveformJob& job, WaveformResult& out) {
    if (!job.system || !job.request.live()) return false;
    const auto& req = job.req;
    const auto& api = job.api;
    void* sound = nullptr;
    if (api.system_create_sound(job.system, req.resolved_path.c_str(),
                                 kFmodModeOpenOnly | kFmodModeCreateStream, nullptr, &sound) != 0 ||
        !sound) {
        out.error = "FMOD failed to open audio stream";
        return false;
    }
    struct SoundGuard {
        int (*rel)(void*) = nullptr;
        void* s = nullptr;
        ~SoundGuard() { if (rel && s) (void)rel(s); }
    } guard{api.sound_release, sound};

    int stype = 0, sfmt = 0, channels = 0, bits = 0;
    if (api.sound_get_format(sound, &stype, &sfmt, &channels, &bits) != 0 || channels <= 0 || channels > 32 || bits <= 0) {
        out.error = "FMOD failed to query audio format";
        return false;
    }
    float freq = 44100.0f;
    int prio = 0;
    if (api.sound_get_defaults) {
        (void)api.sound_get_defaults(sound, &freq, &prio);
    }
    if (!std::isfinite(freq) || freq < 1000.0f) freq = 44100.0f;

    uint32_t length_ms = 0;
    (void)api.sound_get_length(sound, &length_ms, FmodApiTable::kTimeUnitMs);
    uint32_t length_pcm_bytes = 0;
    (void)api.sound_get_length(sound, &length_pcm_bytes, 4u /* FMOD_TIMEUNIT_PCMBYTES */);

    const uint32_t bps = static_cast<uint32_t>(bits / 8);
    if (bps == 0 || bps > 4u) {
        out.error = "Unsupported FMOD PCM bit depth";
        return false;
    }
    const uint32_t frame_bytes = bps * static_cast<uint32_t>(channels);
    const uint64_t est_frames = (length_pcm_bytes >= frame_bytes)
        ? (length_pcm_bytes / frame_bytes)
        : static_cast<uint64_t>((static_cast<double>(length_ms) * static_cast<double>(freq)) / 1000.0);
    const uint64_t total_frames = std::max<uint64_t>(1ull, est_frames);

    const int32_t bin_count = std::clamp(req.bins, 16, 4096);
    const int32_t dur_ms = static_cast<int32_t>(std::min<uint32_t>(length_ms, static_cast<uint32_t>(INT32_MAX)));
    const int32_t start_ms = std::clamp(req.start_ms, 0, dur_ms);
    const int32_t end_ms = (req.end_ms >= 0) ? std::clamp(req.end_ms, start_ms, dur_ms) : dur_ms;
    const uint64_t start_frame = std::min<uint64_t>((static_cast<uint64_t>(start_ms) * static_cast<uint64_t>(freq)) / 1000ull, total_frames);
    uint64_t end_frame = std::min<uint64_t>((static_cast<uint64_t>(end_ms) * static_cast<uint64_t>(freq)) / 1000ull, total_frames);
    if (end_frame <= start_frame) end_frame = total_frames;
    const uint64_t range_frames = std::max<uint64_t>(1ull, end_frame - start_frame);

    std::vector<double> accum(static_cast<size_t>(bin_count), 0.0);
    std::vector<uint64_t> counts(static_cast<size_t>(bin_count), 0ull);
    std::vector<uint8_t> chunk(32768u);
    uint64_t cur_frame = 0;
    const bool is_fmod_float = (sfmt == 5 /* FMOD_SOUND_FORMAT_PCMFLOAT */);

    while (cur_frame < end_frame) {
        if (!job.request.live()) return false;
        uint32_t got = 0;
        const int rc = api.sound_read_data(sound, chunk.data(), static_cast<uint32_t>(chunk.size()), &got);
        if (got > chunk.size()) return false;
        if (got < frame_bytes) break;
        const uint64_t got_frames = got / frame_bytes;
        for (uint64_t f = 0; f < got_frames; ++f, ++cur_frame) {
            if (cur_frame < start_frame) continue;
            if (cur_frame >= end_frame) break;
            const uint8_t* fp = chunk.data() + static_cast<size_t>(f * frame_bytes);
            double amp = 0.0;
            for (int c = 0; c < channels; ++c) {
                const uint8_t* sp = fp + static_cast<size_t>(c * static_cast<int>(bps));
                double s = 0.0;
                if (is_fmod_float && bps == 4u) {
                    float fv = 0.0f;
                    std::memcpy(&fv, sp, sizeof(float));
                    s = std::isfinite(fv) ? std::clamp(static_cast<double>(fv), -1.0, 1.0) : 0.0;
                } else if (bps == 2u) {
                    s = static_cast<double>(static_cast<int16_t>(read_u16_le(sp))) / 32768.0;
                } else if (bps == 1u) {
                    s = (static_cast<double>(sp[0]) - 128.0) / 128.0;
                } else if (bps == 3u) {
                    int32_t v = static_cast<int32_t>(sp[0]) | (static_cast<int32_t>(sp[1]) << 8) |
                                (static_cast<int32_t>(sp[2]) << 16);
                    if (v & 0x800000) v |= ~0xFFFFFF;
                    s = static_cast<double>(v) / 8388608.0;
                } else {
                    s = static_cast<double>(static_cast<int32_t>(read_u32_le(sp))) / 2147483648.0;
                }
                const double a = std::fabs(s);
                if (req.rms_mode) amp += a * a;
                else if (a > amp) amp = a;
            }
            if (req.rms_mode) amp /= static_cast<double>(channels);
            const size_t bidx = std::min<size_t>(
                static_cast<size_t>(((cur_frame - start_frame) * static_cast<uint64_t>(bin_count)) / range_frames),
                static_cast<size_t>(bin_count - 1));
            if (req.rms_mode) {
                accum[bidx] += amp;
                counts[bidx] += 1u;
            } else if (amp > accum[bidx]) {
                accum[bidx] = amp;
            }
        }
        if (rc != 0) break;
    }

    out.bins.resize(static_cast<size_t>(bin_count), 0.0f);
    double max_val = 0.0;
    for (int32_t i = 0; i < bin_count; ++i) {
        const size_t idx = static_cast<size_t>(i);
        const double v = req.rms_mode
            ? (counts[idx] > 0 ? std::sqrt(accum[idx] / static_cast<double>(counts[idx])) : 0.0)
            : accum[idx];
        out.bins[idx] = static_cast<float>(std::clamp(v, 0.0, 1.0));
        if (v > max_val) max_val = v;
    }
    if (max_val > 1e-6 && max_val < 0.999) {
        const float inv = static_cast<float>(1.0 / max_val);
        for (float& b : out.bins) b = std::clamp(b * inv, 0.0f, 1.0f);
    }
    out.ok = true;
    out.duration_ms = dur_ms;
    out.sample_rate = static_cast<int32_t>(freq);
    out.channels = channels;
    return true;
}

WaveformResult FmodAudioService::decode_waveform_sync(const PendingWaveformJob& job) {
    const auto& req = job.req;
    WaveformResult res{};
    if (req.resolved_path.empty()) {
        res.error = "Audio path is empty";
        return res;
    }
    const std::string fp_before = job.file_fingerprint.empty()
        ? compute_waveform_file_fingerprint(req.resolved_path)
        : job.file_fingerprint;
    const std::string key = build_waveform_cache_key(req, fp_before);
    if (auto cached = lookup_waveform_cache(key)) {
        return *cached;
    }

    const auto maybe_cache = [&](const WaveformResult& decoded) {
        // Never write stale or cancelled decodes into the shared cache.
        if (!decoded.ok || !job.request.live()) return;
        const std::string fp_after = compute_waveform_file_fingerprint(req.resolved_path);
        if (fp_after != fp_before) return;
        store_waveform_cache(key, decoded, req.song_id, req.asset_revision, job.request.owner());
    };

    if (decode_wav_waveform(req, job.request, res)) {
        maybe_cache(res);
        return res;
    }
    if (!job.request.live()) {
        res.error = "cancelled";
        return res;
    }
    if (res.error.empty() && decode_waveform_via_fmod(job, res)) {
        maybe_cache(res);
        return res;
    }
    if (!job.request.live()) {
        res.error = "cancelled";
        return res;
    }
    if (res.error.empty()) {
        res.error = "Audio decoder unavailable for this format on current platform";
    }
    return res;
}

void FmodAudioService::ensure_waveform_worker_locked() {
    if (!waveform_worker_.joinable()) {
        waveform_stop_ = false;
        waveform_worker_ = std::thread([this]() { waveform_worker_loop(); });
    }
}

void FmodAudioService::waveform_worker_loop() {
    while (true) {
        PendingWaveformJob job;
        {
            std::unique_lock lock(waveform_mutex_);
            waveform_cv_.wait(lock, [this]() { return waveform_stop_ || !waveform_queue_.empty(); });
            if (waveform_stop_) return;
            job = std::move(waveform_queue_.front());
            waveform_queue_.pop_front();
            ++waveform_in_flight_;
            record_waveform_state_locked(job.request.id(), AudioWaveformState::Decoding);
        }

        struct InFlightGuard {
            FmodAudioService* self;
            ~InFlightGuard() {
                std::lock_guard lock(self->waveform_mutex_);
                if (self->waveform_in_flight_ > 0) --self->waveform_in_flight_;
            }
        } in_flight_guard{this};

        MainThreadDispatcher::Activity activity(active_dispatcher());
        if (!activity.accepting()) return;
        if (!job.request.live()) {
            std::lock_guard lock(waveform_mutex_);
            record_waveform_state_locked(job.request.id(), AudioWaveformState::Cancelled, nullptr, "cancelled");
            continue;
        }
        WaveformResult result;
        try {
            result = decode_waveform_sync(job);
        } catch (...) {
            result.error = "Waveform decoding failed";
        }
        const bool still_live = job.request.live();
        const auto phase = result.ok ? RequestPhase::Succeeded : RequestPhase::Failed;
        if (still_live) {
            const bool settled = job.request.complete(phase, result.ok ? "" : "decode_failed", result);
            std::lock_guard lock(waveform_mutex_);
            if (settled) {
                record_waveform_state_locked(
                    job.request.id(),
                    result.ok ? AudioWaveformState::Succeeded : AudioWaveformState::Failed,
                    &result);
            } else {
                record_waveform_state_locked(job.request.id(), AudioWaveformState::Cancelled, nullptr, "cancelled");
            }
        } else {
            std::lock_guard lock(waveform_mutex_);
            record_waveform_state_locked(job.request.id(), AudioWaveformState::Cancelled, nullptr, "cancelled");
        }
    }
}

std::string FmodAudioService::resolve_waveform_source_path(
    std::string_view song_id,
    int32_t difficulty,
    std::string_view explicit_path,
    const std::optional<std::string>& custom_audio_override,
    const HostPathResolverFn& vfs_resolver) {
    if (!explicit_path.empty()) {
        if (vfs_resolver) {
            if (auto resolved = vfs_resolver(explicit_path); resolved && !resolved->empty()) {
                return *resolved;
            }
        }
        return std::string(explicit_path);
    }
    if (!song_id.empty()) {
        if (custom_audio_override && !custom_audio_override->empty()) {
            return *custom_audio_override;
        }
        if (vfs_resolver) {
            const std::string base_dir = "songs/" + std::string(song_id) + "/";
            if (difficulty >= 0 && difficulty <= 4) {
                for (const char* ext : {".ogg", ".wav", ".mp3"}) {
                    if (auto p = vfs_resolver(base_dir + std::to_string(difficulty) + ext); p && !p->empty()) {
                        return *p;
                    }
                }
            }
            for (const char* name : {"base.ogg", "base.wav", "base.mp3"}) {
                if (auto p = vfs_resolver(base_dir + name); p && !p->empty()) {
                    return *p;
                }
            }
        }
    }
    return {};
}

uint64_t FmodAudioService::extract_waveform(std::string owner_mod_id,
                                            WaveformRequest req,
                                            WaveformCallback cb,
                                            std::chrono::milliseconds timeout) {
    auto* dispatcher = active_dispatcher();
    if (!cb || req.resolved_path.empty() || (dispatcher->has_main_thread() && !dispatcher->is_main_thread())) return 0;
    req.bins = std::clamp(req.bins, 16, 4096);
    const std::string fp = compute_waveform_file_fingerprint(req.resolved_path);
    const std::string key = build_waveform_cache_key(req, fp);

    auto request = dispatcher->accept_request(owner_mod_id, dispatcher_owner_, timeout);
    if (!request) return 0;
    const uint64_t req_id = request.id();
    const auto caller = core::current_owner();
    auto alive_flag = service_alive_;

    if (!request.subscribe([this, alive_flag, cb = std::move(cb)](const RequestReceipt& receipt) {
            WaveformResult out{};
            AudioWaveformState st = AudioWaveformState::Failed;
            if (auto* res = std::any_cast<WaveformResult>(&receipt.result)) {
                out = *res;
                st = out.ok ? AudioWaveformState::Succeeded : AudioWaveformState::Failed;
            } else {
                out.ok = false;
                if (receipt.phase == RequestPhase::Cancelled) {
                    out.error = "cancelled";
                    st = AudioWaveformState::Cancelled;
                } else if (receipt.phase == RequestPhase::TimedOut || receipt.phase == RequestPhase::Unconfirmed) {
                    out.error = "timeout";
                    st = AudioWaveformState::TimedOut;
                } else {
                    out.error = receipt.error.empty() ? "decode_failed" : receipt.error;
                    st = AudioWaveformState::Failed;
                }
            }
            if (alive_flag && alive_flag->load(std::memory_order_acquire)) {
                std::lock_guard lock(waveform_mutex_);
                record_waveform_state_locked(receipt.id, st, &out, out.error);
            }
            cb(receipt.id, out);
        })) {
        request.cancel();
        return 0;
    }

    auto register_record = [&](AudioWaveformState initial_state, const WaveformResult* cached_res) {
        std::lock_guard lock(waveform_mutex_);
        WaveformRecord rec{};
        rec.request = (initial_state == AudioWaveformState::Queued) ? request : AsyncRequest{};
        rec.owner = caller;
        rec.owner_mod_id = owner_mod_id;
        rec.status.request_id = req_id;
        rec.status.state = initial_state;
        if (cached_res) {
            rec.status.ok = cached_res->ok;
            rec.status.cache_hit = cached_res->cache_hit;
            rec.status.duration_ms = cached_res->duration_ms;
            rec.status.terminal = true;
        }
        waveform_records_[req_id] = std::move(rec);
        waveform_records_order_.push_back(req_id);
        while (waveform_records_order_.size() > kWaveformRetainedStatuses) {
            const uint64_t evict_id = waveform_records_order_.front();
            waveform_records_order_.pop_front();
            if (auto it = waveform_records_.find(evict_id); it != waveform_records_.end() && it->second.status.terminal) {
                waveform_records_.erase(it);
            }
        }
    };

    if (auto cached = lookup_waveform_cache(key)) {
        register_record(AudioWaveformState::Succeeded, &(*cached));
        if (request.complete(RequestPhase::Succeeded, {}, std::move(*cached))) return req_id;
    } else {
        void* system = waveform_system();
        try {
            std::lock_guard lock(waveform_mutex_);
            std::erase_if(waveform_queue_, [](const auto& job) { return !job.request.live(); });
            if (!waveform_stop_ && request.live() &&
                (waveform_queue_.size() + waveform_in_flight_) < kWaveformMaxInFlight) {
                ensure_waveform_worker_locked();
                WaveformRecord rec{};
                rec.request = request;
                rec.owner = caller;
                rec.owner_mod_id = owner_mod_id;
                rec.status.request_id = req_id;
                rec.status.state = AudioWaveformState::Queued;
                waveform_records_[req_id] = std::move(rec);
                waveform_records_order_.push_back(req_id);
                while (waveform_records_order_.size() > kWaveformRetainedStatuses) {
                    const uint64_t evict_id = waveform_records_order_.front();
                    waveform_records_order_.pop_front();
                    if (auto it = waveform_records_.find(evict_id);
                        it != waveform_records_.end() && it->second.status.terminal) {
                        waveform_records_.erase(it);
                    }
                }
                waveform_queue_.push_back(PendingWaveformJob{request, std::move(req), fp, system, api_});
                waveform_cv_.notify_one();
                return req_id;
            }
        } catch (const std::exception&) {
            // Failed admission must not retain the subscriber.
        }
    }
    request.retire();
    return 0;
}

bool FmodAudioService::cancel_waveform(uint64_t request_id) {
    if (request_id == 0) return false;
    const auto caller = core::current_owner();
    AsyncRequest to_cancel;
    {
        std::lock_guard lock(waveform_mutex_);
        auto it = waveform_records_.find(request_id);
        if (it == waveform_records_.end()) return false;
        if (caller && it->second.owner != caller) return false;
        if (it->second.status.terminal) return false;
        to_cancel = it->second.request;
        it->second.status.state = AudioWaveformState::Cancelled;
        it->second.status.terminal = true;
        it->second.status.ok = false;
        it->second.status.error = "cancelled";
        it->second.request = {};
        std::erase_if(waveform_queue_, [request_id](const auto& job) {
            return job.request.id() == request_id;
        });
    }
    if (to_cancel) {
        (void)to_cancel.cancel();
        return true;
    }
    return true;
}

std::optional<AudioWaveformStatus> FmodAudioService::waveform_status(uint64_t request_id) const {
    if (request_id == 0) return std::nullopt;
    const auto caller = core::current_owner();
    std::lock_guard lock(waveform_mutex_);
    auto it = waveform_records_.find(request_id);
    if (it == waveform_records_.end()) return std::nullopt;
    if (caller && it->second.owner != caller) return std::nullopt;
    return it->second.status;
}

} // namespace ark::runtime
