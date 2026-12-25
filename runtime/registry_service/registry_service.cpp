#include "registry_service/registry_service.hpp"

#include <algorithm>
#include <utility>

namespace ark::runtime {

bool RegistryService::is_valid_kind(std::string_view kind) noexcept {
    if (kind.empty() || kind.size() > 48) return false;
    for (unsigned char c : kind) {
        const bool ok = (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_';
        if (!ok) return false;
    }
    return true;
}

bool RegistryService::is_valid_local_name(std::string_view local_name) noexcept {
    return is_valid_registry_local_name(local_name);
}

std::optional<std::string> RegistryService::qualify_id(std::string_view owner_mod_id,
                                                       std::string_view name_or_qualified,
                                                       bool allow_builtin_ns,
                                                       std::string* out_error) {
    return qualify_registry_id(owner_mod_id, name_or_qualified, allow_builtin_ns, out_error);
}

RegistryService::RegistryService(core::ILogger* logger) : logger_(logger) {
    std::lock_guard lock(mutex_);
    seed_builtin_descriptors_locked();
}

void RegistryService::seed_builtin_descriptors_locked() {
    auto add_builtin = [&](std::string kind,
                           std::string local_name,
                           std::string base_id,
                           std::string desc,
                           AccessTier tier,
                           std::string cap,
                           std::unordered_map<std::string, std::string> attrs = {}) {
        TypeDescriptor td;
        td.kind = std::move(kind);
        td.id = std::string(kBuiltinNamespace) + ":" + local_name;
        td.owner_mod_id = std::string(kBuiltinNamespace);
        td.base_id = std::move(base_id);
        td.version = ARK_LOADER_VERSION;
        td.description = std::move(desc);
        td.access_tier = tier;
        td.required_capability = std::move(cap);
        td.builtin = true;
        td.attributes = std::move(attrs);
        registries_[td.kind][td.id] = std::move(td);
    };

    // Built-in Scene Role Descriptors
    add_builtin("scene", "scene", "", "Base primary scene contract", AccessTier::Standard, "");
    add_builtin("scene", "Start", "ark:scene", "Title / startup scene", AccessTier::Standard, "",
                {{"native_class", "StartScene"}});
    add_builtin("scene", "MainMenu", "ark:scene", "Main menu hub scene", AccessTier::Standard, "",
                {{"native_class", "MainMenuScene"}});
    add_builtin("scene", "PackSelect", "ark:scene", "Pack selection view role", AccessTier::Standard, "",
                {{"native_class", "SongSelectScene"}, {"layer", "PackListLayer"}, {"objects", "Selection,List"}});
    add_builtin("scene", "SongSelect", "ark:scene", "Song selection scene role", AccessTier::Standard, "",
                {{"native_class", "SongSelectScene"},
                 {"objects", "Chart,Selection,Presentation"},
                 {"presentation_writable", "title,artist,jacket"}});
    add_builtin("scene", "GameScene", "ark:scene", "Active gameplay scene role", AccessTier::Standard, "",
                {{"native_class", "GameScene"},
                 {"objects", "HUD,Chart,Judgement,Track,Run"},
                 {"hud_writable", "title,artist,difficulty,jacket"}});
    add_builtin("scene", "Results", "ark:scene", "Completed run result scene role", AccessTier::Standard, "",
                {{"native_class", "NormalGameResultScene"}, {"objects", "Run,Result"}});
    add_builtin("scene", "StoryBrowser", "ark:scene", "Story act & entry browser role", AccessTier::Standard, "",
                {{"native_class", "StorySceneV2"}, {"objects", "Selection,List"}});
    add_builtin("scene", "StoryPlay", "ark:scene", "Visual novel playback scene role", AccessTier::Standard, "",
                {{"native_class", "VNScene"}, {"objects", "Playback"}});
    add_builtin("scene", "WorldMap", "ark:scene", "Offline/custom world map scene role", AccessTier::Standard, "",
                {{"native_class", "MapScene"}, {"objects", "Selection,List,Progress"}});
    add_builtin("scene", "CourseSelect", "ark:scene", "Offline/custom course & Dan gauntlet scene role", AccessTier::Standard, "",
                {{"native_class", "CourseSelectScene"}, {"objects", "Selection,List,Presentation"}});

    // Built-in Course & Modifier Base Descriptors
    add_builtin("course", "course", "", "Base offline custom Course / Dan gauntlet descriptor",
                AccessTier::OfflineNotSaved, "");
    add_builtin("modifier", "modifier", "", "Base composable gameplay/visual modifier descriptor",
                AccessTier::OfflineNotSaved, "");

    // Built-in Note Type Descriptors (stock carriers)
    add_builtin("note_type", "note", "", "Base composable note descriptor", AccessTier::Standard, "");
    add_builtin("note_type", "tap", "ark:note", "Stock ground tap note", AccessTier::Standard, "",
                {{"plane", "xz"}, {"sustained", "false"}});
    add_builtin("note_type", "hold", "ark:note", "Stock ground hold note", AccessTier::Standard, "",
                {{"plane", "xz"}, {"sustained", "true"}});
    add_builtin("note_type", "arc", "ark:note", "Stock sky arc note", AccessTier::Standard, "",
                {{"plane", "xy"}, {"sustained", "true"}});
    add_builtin("note_type", "skyline", "ark:note", "Stock void skyline trace", AccessTier::Standard, "",
                {{"plane", "xy"}, {"sustained", "false"}});
    add_builtin("note_type", "arctap", "ark:note", "Stock sky arctap note", AccessTier::Standard, "",
                {{"plane", "xy"}, {"sustained", "false"}});
    add_builtin("note_type", "flick", "ark:note", "Stock flick note", AccessTier::Standard, "",
                {{"plane", "xz"}, {"sustained", "false"}});

    // Built-in Service Domain Descriptors
    struct BuiltinSvc {
        const char* name;
        const char* desc;
        AccessTier tier;
        const char* cap;
    };
    static constexpr BuiltinSvc kServices[] = {
        {"vfs", "Virtual File System asset overlay", AccessTier::Standard, ""},
        {"charts", "Custom chart registration & songlist merging", AccessTier::OfflineNotSaved, ""},
        {"catalog", "Read-only pack/song library index & live SongDatabase/PackList hot registration", AccessTier::Standard, ""},
        {"live_catalog", "In-memory SongDatabase/PackList hot registration, custom-song native routing & official-ID collision guard", AccessTier::OfflineNotSaved, ""},
        {"aff", "Structured AFF AST parser & serializer", AccessTier::Standard, ""},
        {"unlocks", "Custom/sandbox-only unlock rule engine", AccessTier::OfflineNotSaved, ""},
        {"song_select", "SongSelect view control & presentation takeover", AccessTier::Standard, ""},
        {"play", "Programmatic song launch & run lifecycle hooks", AccessTier::Standard, ""},
        {"notes", "Composable custom note type & AFF keyword pipeline", AccessTier::OfflineNotSaved, ""},
        {"chart_pipeline", "Native 4-stage chart compilation hooks (TokenStream/AST/LogicFactory/RenderFactory)", AccessTier::OfflineNotSaved, ""},
        {"input_pipeline", "Active multi-touch gesture state machines, dynamic continuous hitboxes & offline autoplay/timing rules", AccessTier::OfflineNotSaved, ""},
        {"gameplay_timeline", "Native chart clock, synchronized rate and relaunch", AccessTier::OfflineNotSaved, "timeline_control"},
        {"native_menu", "Native SettingsLayerV2 pages and pause overlay extensions", AccessTier::Standard, ""},
        {"anomaly", "Runtime SpecialSceneModifier policy control", AccessTier::OfflineNotSaved, ""},
        {"ui", "Generation-safe Cocos2d-x node & DrawNode bridge", AccessTier::Standard, ""},
        {"ui_tree", "Universal Cocos2d-x scene graph inspector, widget/layout surgery & .csb load patcher", AccessTier::Standard, ""},
        {"gfx", "Dynamic GLSL shaders, full-screen post-processing, 3D quads, native video & GL render passes", AccessTier::Standard, ""},
        {"live_art", "Dynamic character illustrations (layered rigs, flipbooks, Sprite3D, alpha video, gyro parallax & Live2D/Spine plugin host)", AccessTier::Standard, ""},
        {"i18n", "Global .mo and CSB BinLocalizationManager translation override engine", AccessTier::Standard, ""},
        {"theme", "Custom font overrides and declarative theme/skin/soundpack manager", AccessTier::Standard, ""},
        {"partners", "Owned partner visual/live-art overrides, offline custom partners & polymorphic CharacterAbility skill engine", AccessTier::OfflineNotSaved, ""},
        {"fx", "Frame-driven tween & visual effect engine", AccessTier::Standard, ""},
        {"settings", "Multi-mod persistent settings registry", AccessTier::Standard, ""},
        {"audio", "FMOD SFX/BGM playback control", AccessTier::CapabilityGated, "audio_control"},
        {"game", "Live GameScene telemetry & offline sandbox controls", AccessTier::Standard, ""},
        {"storage", "Per-mod sandboxed persistent KV store", AccessTier::Standard, ""},
        {"history", "Isolated offline best scores, clear lamps & recent run history", AccessTier::Standard, ""},
        {"profile", "Offline player profile & partner selection state", AccessTier::Standard, ""},
        {"results", "Independent post-run results presentation & retry routing", AccessTier::Standard, ""},
        {"story", "Custom offline story routes, acts, entries & VNScript command runtime", AccessTier::Standard, ""},
        {"world", "Offline custom world chapters, maps, steps, step formulas & isolated rewards", AccessTier::OfflineNotSaved, ""},
        {"events", "Lifecycle, frame & judgement event subscriptions", AccessTier::Standard, ""},
        {"scenes", "Lifetime-bound scene handles & per-mod scene aliases", AccessTier::Standard, ""},
        {"registry", "Typed descriptor registry & host capability profile", AccessTier::Standard, ""},
        {"hooks", "Observer/Modifier/Exclusive-Claim hook arbitration", AccessTier::Standard, ""},
        {"mods", "Cross-Mod public API export/require & unified event bus", AccessTier::Standard, ""},
        {"ipc", "Loopback 127.0.0.1 TCP/WebSocket local editor IPC bridge", AccessTier::CapabilityGated, "local_ipc"},
        {"webview", "Sandboxed native WebView UI bridge & structured RPC channel", AccessTier::CapabilityGated, "webview_ui"},
        {"wasm", "Sandboxed WebAssembly (WAMR) instruction-metered module runtime", AccessTier::Standard, ""},
        {"platform_bridge", "Android SAF picker, native AlertDialogs, secure streaming ZIP & SHA-256 revisioned asset store", AccessTier::CapabilityGated, "file_import"},
        {"net", "Offline mock responses and user-configured endpoints for Mod requests", AccessTier::CapabilityGated, "net_route"},
        {"net_diagnostics", "Read-only metadata for a Mod's controlled network requests", AccessTier::CapabilityGated, "net_observe"},
        {"modes", "Offline custom Course/Dan gauntlets and composable modifier registry", AccessTier::OfflineNotSaved, ""},
        {"replay", "Deterministic replay recorder, offline replay player and real-time Ghost/PB pace engine", AccessTier::Standard, ""},
        {"manager", "Hot reload & mod lifecycle management", AccessTier::Standard, ""},
    };
    for (const auto& svc : kServices) {
        add_builtin("service", svc.name, "", svc.desc, svc.tier, svc.cap);
    }
}

void RegistryService::set_host_profile(HostProfile profile) {
    std::lock_guard lock(mutex_);
    host_profile_ = std::move(profile);
}

bool RegistryService::add_extension_capabilities(const std::vector<std::string>& capabilities) {
    std::shared_ptr<CapabilitySnapshot> source;
    {
        std::lock_guard lock(mutex_);
        source = capability_snapshot_;
    }
    return source && source->add_registered(capabilities);
}

void RegistryService::bind_capability_snapshot(std::shared_ptr<CapabilitySnapshot> snapshot) {
    std::lock_guard lock(mutex_);
    capability_snapshot_ = std::move(snapshot);
}

std::shared_ptr<const CapabilityGraph> RegistryService::capability_view() const {
    std::lock_guard lock(mutex_);
    return capability_snapshot_ ? capability_snapshot_->load() : nullptr;
}

void RegistryService::set_sandbox_mode(ArkSandboxMode mode) {
    std::lock_guard lock(mutex_);
    host_profile_.sandbox_mode = mode;
}

void RegistryService::set_network_mode(ArkNetworkMode mode, std::string_view community_server_id) {
    std::lock_guard lock(mutex_);
    host_profile_.network_mode = mode;
    host_profile_.community_server_id =
        (mode == ARK_NET_MODE_COMMUNITY) ? std::string(community_server_id) : std::string{};
}

void RegistryService::set_safe_mode(bool safe_mode) {
    std::lock_guard lock(mutex_);
    host_profile_.safe_mode = safe_mode;
}

HostProfile RegistryService::host_profile() const {
    std::lock_guard lock(mutex_);
    auto profile = host_profile_;
    if (const auto graph = capability_snapshot_ ? capability_snapshot_->load() : nullptr) {
        profile.capability_version = graph->version;
        profile.scene_generation = graph->scene_generation;
        profile.scene_active = graph->scene_active;
        profile.binding_enforcement_active = graph->binding_enforcement_active;
        profile.binding_coverage_ratio = graph->binding_coverage_ratio;
        profile.total_required_bindings = graph->total_required_bindings;
        profile.satisfied_required_bindings = graph->satisfied_required_bindings;
        profile.supported_capabilities = graph->active_capabilities;
        profile.degraded_capabilities = graph->degraded_capabilities;
        profile.degraded_modules = graph->degraded_modules;
        profile.module_capabilities = graph->modules;
        profile.capability_statuses = graph->capability_statuses;
    }
    return profile;
}

bool RegistryService::has_host_capability(std::string_view capability) const {
    if (capability.empty()) return false;
    std::lock_guard lock(mutex_);
    if (const auto graph = capability_snapshot_ ? capability_snapshot_->load() : nullptr) {
        return graph->has_capability(capability);
    }
    return std::ranges::find(host_profile_.supported_capabilities, capability) !=
           host_profile_.supported_capabilities.end();
}

bool RegistryService::is_host_module_active(std::string_view module_id) const {
    if (module_id.empty()) return false;
    std::lock_guard lock(mutex_);
    if (const auto graph = capability_snapshot_ ? capability_snapshot_->load() : nullptr) {
        return graph->is_module_active(module_id);
    }
    for (const auto& m : host_profile_.module_capabilities) {
        if (m.module_id == module_id) return m.is_active();
    }
    return false;
}

std::optional<std::string> RegistryService::register_descriptor(std::string_view owner_mod_id,
                                                                std::string_view kind,
                                                                std::string_view local_name,
                                                                TypeDescriptor spec,
                                                                std::string* out_error) {
    if (!track_owner(owner_mod_id)) return std::nullopt;
    if (!is_valid_kind(kind)) {
        if (out_error) *out_error = "invalid registry kind (allowed: lowercase a-z, 0-9, '_')";
        return std::nullopt;
    }

    auto qid = qualify_id(owner_mod_id, local_name, false, out_error);
    if (!qid) return std::nullopt;

    static constexpr size_t kMaxDescriptorsPerMod = 256u;
    static constexpr size_t kMaxAttrsPerDescriptor = 64u;
    if (spec.attributes.size() > kMaxAttrsPerDescriptor) {
        if (out_error) *out_error = "descriptor attribute count exceeds limit (64)";
        return std::nullopt;
    }

    std::lock_guard lock(mutex_);
    size_t owned_count = 0;
    for (const auto& [_, b] : registries_) {
        for (const auto& [__, d] : b) {
            if (!d.builtin && d.owner_mod_id == owner_mod_id) ++owned_count;
        }
    }
    if (owned_count >= kMaxDescriptorsPerMod) {
        if (out_error) *out_error = "per-mod descriptor registration limit exceeded (256)";
        return std::nullopt;
    }
    auto& bucket = registries_[std::string(kind)];
    if (bucket.find(*qid) != bucket.end()) {
        if (out_error) *out_error = "descriptor already registered: " + *qid;
        return std::nullopt;
    }
    if (!spec.base_id.empty() && bucket.find(spec.base_id) == bucket.end()) {
        if (out_error) {
            *out_error = "base descriptor '" + spec.base_id + "' not found in kind '" + std::string(kind) + "'";
        }
        return std::nullopt;
    }

    spec.kind = std::string(kind);
    spec.id = *qid;
    spec.owner_mod_id = std::string(owner_mod_id);
    spec.builtin = false;
    spec.activation = core::current_owner();
    if (spec.version.empty()) spec.version = "1.0.0";
    bucket.emplace(*qid, std::move(spec));
    return qid;
}

bool RegistryService::register_or_update_internal(TypeDescriptor descriptor, std::string* out_error) {
    if (!is_valid_kind(descriptor.kind)) {
        if (out_error) *out_error = "invalid registry kind";
        return false;
    }
    if (descriptor.id.empty() || descriptor.owner_mod_id.empty()) {
        if (out_error) *out_error = "internal descriptor requires non-empty id and owner_mod_id";
        return false;
    }
    static constexpr size_t kMaxDescriptorsPerMod = 256u;
    static constexpr size_t kMaxAttrsPerDescriptor = 64u;
    if (descriptor.attributes.size() > kMaxAttrsPerDescriptor) {
        if (out_error) *out_error = "descriptor attribute count exceeds limit (64)";
        return false;
    }
    if (!track_owner(descriptor.owner_mod_id)) {
        if (out_error) *out_error = "failed to track descriptor owner";
        return false;
    }
    std::lock_guard lock(mutex_);
    descriptor.activation = core::current_owner();
    if (descriptor.activation && descriptor.builtin) {
        if (out_error) *out_error = "mod activation cannot register built-in descriptor";
        return false;
    }
    auto& bucket = registries_[descriptor.kind];
    const auto existing = bucket.find(descriptor.id);
    if (existing != bucket.end() && !core::same_owner(existing->second.activation)) {
        if (out_error) *out_error = "descriptor belongs to a different activation";
        return false;
    }
    if (existing != bucket.end() && existing->second.builtin && !descriptor.builtin) {
        if (out_error) *out_error = "cannot overwrite built-in descriptor: " + descriptor.id;
        return false;
    }
    if (existing == bucket.end() && !descriptor.builtin && descriptor.owner_mod_id != kBuiltinNamespace) {
        size_t owned_count = 0;
        for (const auto& [_, b] : registries_) {
            for (const auto& [__, d] : b) {
                if (!d.builtin && d.owner_mod_id == descriptor.owner_mod_id) ++owned_count;
            }
        }
        if (owned_count >= kMaxDescriptorsPerMod) {
            if (out_error) *out_error = "per-mod descriptor registration limit exceeded (256)";
            return false;
        }
    }
    if (descriptor.version.empty()) descriptor.version = "1.0.0";
    bucket.insert_or_assign(descriptor.id, std::move(descriptor));
    return true;
}

bool RegistryService::unregister_descriptor(std::string_view kind,
                                            std::string_view qualified_id,
                                            std::string_view requester_mod_id) {
    std::lock_guard lock(mutex_);
    auto kind_it = registries_.find(std::string(kind));
    if (kind_it == registries_.end()) return false;
    auto it = kind_it->second.find(std::string(qualified_id));
    if (it == kind_it->second.end()) return false;
    if (it->second.builtin || !core::same_owner(it->second.activation)) return false;
    if (!requester_mod_id.empty() && it->second.owner_mod_id != requester_mod_id) {
        return false;
    }
    kind_it->second.erase(it);
    return true;
}

size_t RegistryService::unregister_mod(std::string_view mod_id) {
    if (mod_id.empty() || mod_id == kBuiltinNamespace) return 0;
    std::lock_guard lock(mutex_);
    size_t removed = 0;
    for (auto& [kind, bucket] : registries_) {
        (void)kind;
        for (auto it = bucket.begin(); it != bucket.end();) {
            if (!it->second.builtin && it->second.activation == core::current_owner() && it->second.owner_mod_id == mod_id) {
                it = bucket.erase(it);
                ++removed;
            } else {
                ++it;
            }
        }
    }
    if (removed > 0 && logger_) {
        logger_->log(ARK_LOG_INFO, "Registry",
                     "Unregistered " + std::to_string(removed) + " descriptors for mod '" +
                         std::string(mod_id) + "'");
    }
    return removed;
}

bool RegistryService::has(std::string_view kind, std::string_view qualified_id) const {
    std::lock_guard lock(mutex_);
    auto kind_it = registries_.find(std::string(kind));
    if (kind_it == registries_.end()) return false;
    return kind_it->second.find(std::string(qualified_id)) != kind_it->second.end();
}

std::optional<TypeDescriptor> RegistryService::get(std::string_view kind,
                                                   std::string_view qualified_id) const {
    std::lock_guard lock(mutex_);
    auto kind_it = registries_.find(std::string(kind));
    if (kind_it == registries_.end()) return std::nullopt;
    auto it = kind_it->second.find(std::string(qualified_id));
    if (it == kind_it->second.end()) return std::nullopt;
    return it->second;
}

std::vector<TypeDescriptor> RegistryService::list(std::string_view kind) const {
    std::lock_guard lock(mutex_);
    std::vector<TypeDescriptor> out;
    if (!kind.empty()) {
        auto kind_it = registries_.find(std::string(kind));
        if (kind_it != registries_.end()) {
            out.reserve(kind_it->second.size());
            for (const auto& [id, desc] : kind_it->second) {
                (void)id;
                out.push_back(desc);
            }
        }
    } else {
        for (const auto& [k, bucket] : registries_) {
            (void)k;
            for (const auto& [id, desc] : bucket) {
                (void)id;
                out.push_back(desc);
            }
        }
    }
    std::sort(out.begin(), out.end(), [](const TypeDescriptor& a, const TypeDescriptor& b) {
        if (a.kind != b.kind) return a.kind < b.kind;
        return a.id < b.id;
    });
    return out;
}

std::vector<std::string> RegistryService::list_kinds() const {
    std::lock_guard lock(mutex_);
    std::vector<std::string> kinds;
    kinds.reserve(registries_.size());
    for (const auto& [k, bucket] : registries_) {
        if (!bucket.empty()) kinds.push_back(k);
    }
    std::sort(kinds.begin(), kinds.end());
    return kinds;
}

} // namespace ark::runtime
