#include "ui_service/native_menu_service.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <typeinfo>

#include "ark/core/trampoline_slot_pool.hpp"
#include "ark/core/vfs.hpp"
#include "cocos312/game_string.hpp"
#include "cocos312/node_abi.hpp"
#include "game/platform_bindings.hpp"
#include "game/targets.hpp"
#include "ui_service/ui_bridge_port.hpp"
#include "ui_service/ui_font_fallback.hpp"
#include "storage_service/settings_port.hpp"

namespace ark::runtime {

namespace {

using bindings::GameStdString;
using bindings::GameStdStringBridge;
using bindings::GameplayHotRebuildSignatures;
using bindings::NativeMenuSignatures;

/* ABI-exact libc++ std::string for passing read-only strings to SettingsLayerV2 */
struct RawHostString {
    GameStdString gs{};

    RawHostString() = default;
    explicit RawHostString(std::string_view storage) noexcept
        : gs(GameStdString::make_borrowed(storage)) {}
};

struct RawHostVector {
    void* begin = nullptr;
    void* end = nullptr;
    void* capacity = nullptr;
};

static_assert(sizeof(RawHostString) == 24, "Host libc++ std::string must be 24 bytes");
static_assert(sizeof(RawHostVector) == 24, "Host libc++ std::vector must be 24 bytes");

/* ABI-exact libc++ std::function storage & vtable:
 *  - Android ARM64: 32B SBO storage, __f_ at +0x20
 *  - Apple iOS ARM64: 24B SBO storage, __f_ at +0x18 */
struct NativeClosureVtable;
struct NativeClosure {
    const NativeClosureVtable* vtable = nullptr;
    void* capture = nullptr;
};

struct NativeFunctionStore {
    const NativeClosureVtable* vtable = nullptr;
    void* capture = nullptr;
    void* unused0 = nullptr;
#if !(defined(__APPLE__) && defined(__MACH__))
    void* unused1 = nullptr;
#endif
    void* self = nullptr;
};

#if defined(__APPLE__) && defined(__MACH__)
static_assert(offsetof(NativeFunctionStore, self) == 0x18, "Apple libc++ std::function __f_ must be at +0x18");
#else
static_assert(offsetof(NativeFunctionStore, self) == 0x20, "Android libc++ std::function __f_ must be at +0x20");
#endif

using NativeInvokeFn = uintptr_t (*)(NativeClosure*, uintptr_t, uintptr_t);
using NativeTargetFn = void* (*)(NativeClosure*, void*);

struct NativeClosureVtable {
    void (*dtor)(NativeClosure*);
    void (*deallocate)(NativeClosure*);
    NativeClosure* (*clone_to_heap)(NativeClosure*);
    void (*copy_into)(const NativeClosure*, NativeClosure*);
    void (*destroy)(NativeClosure*);
    void (*destroy_and_free)(NativeClosure*);
    NativeInvokeFn invoke;
    NativeTargetFn target;
    const std::type_info& (*target_type)(const NativeClosure*);
};

struct ClosurePayloadBase {
    std::atomic<uint32_t> refs{1};
    std::shared_ptr<std::atomic<NativeMenuService*>> service_ref;

    explicit ClosurePayloadBase(std::shared_ptr<std::atomic<NativeMenuService*>> ref)
        : service_ref(std::move(ref)) {}
    virtual ~ClosurePayloadBase() = default;

    void add_ref() noexcept {
        refs.fetch_add(1, std::memory_order_relaxed);
    }

    void release() noexcept {
        if (refs.fetch_sub(1, std::memory_order_acq_rel) == 1u) {
            delete this;
        }
    }
};

void nc_destroy_inline(NativeClosure* self) {
    if (!self || !self->capture) return;
    auto* payload = static_cast<ClosurePayloadBase*>(self->capture);
    self->capture = nullptr;
    payload->release();
}

const std::type_info& nc_target_type(const NativeClosure*) { return typeid(void); }

NativeClosure* nc_clone(NativeClosure* self) {
    if (self && self->capture) {
        static_cast<ClosurePayloadBase*>(self->capture)->add_ref();
    }
    auto* copy = static_cast<NativeClosure*>(::operator new(sizeof(NativeClosure)));
    copy->vtable = self ? self->vtable : nullptr;
    copy->capture = self ? self->capture : nullptr;
    return copy;
}

void nc_copy_into(const NativeClosure* src, NativeClosure* dst) {
    if (!dst) return;
    dst->vtable = src ? src->vtable : nullptr;
    dst->capture = src ? src->capture : nullptr;
    if (dst->capture) {
        static_cast<ClosurePayloadBase*>(dst->capture)->add_ref();
    }
}

void nc_destroy_free(NativeClosure* self) {
    nc_destroy_inline(self);
    ::operator delete(self);
}

void* nc_target(NativeClosure*, void*) { return nullptr; }

struct ScopedNativeFunctionStore {
    NativeFunctionStore store{};

    ScopedNativeFunctionStore(const NativeClosureVtable* vt, ClosurePayloadBase* payload) {
        store.vtable = vt;
        store.capture = payload;
        store.self = &store;
    }

    ~ScopedNativeFunctionStore() {
        nc_destroy_inline(reinterpret_cast<NativeClosure*>(&store));
    }

    ScopedNativeFunctionStore(const ScopedNativeFunctionStore&) = delete;
    ScopedNativeFunctionStore& operator=(const ScopedNativeFunctionStore&) = delete;
};

struct RowPayload final : ClosurePayloadBase {
    std::string item_id;
    bool is_action = false;
    bool is_slider = false;
    int32_t slider_steps = 10;

    explicit RowPayload(std::shared_ptr<std::atomic<NativeMenuService*>> ref)
        : ClosurePayloadBase(std::move(ref)) {}
};

struct ButtonPayload final : ClosurePayloadBase {
    uint64_t handle = 0;
    std::string button_id;

    explicit ButtonPayload(std::shared_ptr<std::atomic<NativeMenuService*>> ref)
        : ClosurePayloadBase(std::move(ref)) {}
};

uintptr_t nc_row_getter(NativeClosure* c, uintptr_t, uintptr_t) {
    if (!c || !c->capture) return 0;
    const auto* p = static_cast<const RowPayload*>(c->capture);
    auto* svc = p->service_ref ? p->service_ref->load(std::memory_order_acquire) : nullptr;
    if (!svc) return 0;
    return static_cast<uintptr_t>(svc->eval_row_getter(p->item_id, p->is_action, p->is_slider, p->slider_steps));
}

uintptr_t nc_row_setter(NativeClosure* c, uintptr_t index_by_ref, uintptr_t) {
    if (!c || !c->capture) return 0;
    const auto* p = static_cast<const RowPayload*>(c->capture);
    auto* svc = p->service_ref ? p->service_ref->load(std::memory_order_acquire) : nullptr;
    if (!svc) return 0;
    const int32_t idx = index_by_ref ? *reinterpret_cast<const int32_t*>(index_by_ref) : 0;
    svc->eval_row_setter(p->item_id, p->is_action, p->is_slider, p->slider_steps, idx);
    return 0;
}

uintptr_t nc_pause_button_invoke(NativeClosure* c, uintptr_t, uintptr_t type_by_ref) {
    if (!c || !c->capture) return 0;
    const int32_t ev_type = type_by_ref ? *reinterpret_cast<const int32_t*>(type_by_ref) : -1;
    if (ev_type != 2 /* Widget::TouchEventType::ENDED */) return 0;
    const auto* p = static_cast<const ButtonPayload*>(c->capture);
    auto* svc = p->service_ref ? p->service_ref->load(std::memory_order_acquire) : nullptr;
    if (svc) svc->dispatch_pause_button_click(p->handle, p->button_id);
    return 0;
}

const NativeClosureVtable kRowGetterVt = {
    nc_destroy_inline, nc_destroy_free, nc_clone, nc_copy_into, nc_destroy_inline, nc_destroy_free, nc_row_getter, nc_target, nc_target_type};
const NativeClosureVtable kRowSetterVt = {
    nc_destroy_inline, nc_destroy_free, nc_clone, nc_copy_into, nc_destroy_inline, nc_destroy_free, nc_row_setter, nc_target, nc_target_type};
const NativeClosureVtable kPauseBtnVt = {
    nc_destroy_inline, nc_destroy_free, nc_clone, nc_copy_into, nc_destroy_inline, nc_destroy_free, nc_pause_button_invoke, nc_target, nc_target_type};

using SettingsCreateFn  = void* (*)(void*, void*, void*, void*);
using TabTitleFn        = uintptr_t (*)(const void* context, const void* title);
using PageAppendFn      = uintptr_t (*)(void* page_view, void* page);
using PauseOverlayFn    = bool (*)(void* self, void* a2, void* a3, int32_t mode);
using WidgetAddTouchFn  = void (*)(void* widget, const void* closure);

struct SettingsCreateTag {
    using Service = NativeMenuService;
    static void* invoke(NativeMenuService* svc, SettingsCreateFn next,
                        void* a0, void* a1, void* a2, void* a3) {
        if (svc) svc->handle_settings_create_pre();
        return next ? next(a0, a1, a2, a3) : nullptr;
    }
};

struct TabTitleTag {
    using Service = NativeMenuService;
    static uintptr_t invoke(NativeMenuService* svc, TabTitleFn next, uintptr_t caller,
                            const void* context, const void* title) {
        const uintptr_t res = next ? next(context, title) : 0;
        if (svc) svc->handle_settings_tab_title_post(context, caller);
        return res;
    }
};

struct PageAppendTag {
    using Service = NativeMenuService;
    static uintptr_t invoke(NativeMenuService* svc, PageAppendFn next, uintptr_t caller,
                            void* page_view, void* page) {
        const uintptr_t res = next ? next(page_view, page) : 0;
        if (svc) svc->handle_settings_page_append_post(page_view, caller);
        return res;
    }
};

struct PauseOverlayTag {
    using Service = NativeMenuService;
    static bool invoke(NativeMenuService* svc, PauseOverlayFn next,
                       void* self, void* a2, void* a3, int32_t mode) {
        const bool ok = next ? next(self, a2, a3, mode) : false;
        if (ok && svc) svc->handle_pause_overlay_post(self);
        return ok;
    }
};

using SettingsCreatePool = core::TrampolineSlotPool<SettingsCreateTag, void*(void*, void*, void*, void*), 8>;
using TabTitlePool       = core::CallerTrampolineSlotPool<TabTitleTag, uintptr_t(const void*, const void*), 8>;
using PageAppendPool     = core::CallerTrampolineSlotPool<PageAppendTag, uintptr_t(void*, void*), 8>;
using PauseOverlayPool   = core::TrampolineSlotPool<PauseOverlayTag, bool(void*, void*, void*, int32_t), 8>;

} // namespace

struct NativeMenuService::DetourSlots {
    SettingsCreatePool::Lease settings_create;
    TabTitlePool::Lease tab_title;
    PageAppendPool::Lease page_append;
    PauseOverlayPool::Lease pause_overlay;
};

NativeMenuService::NativeMenuService(ISettingsPort* settings,
                                             IUiBridgePort* ui,
                                             core::ILogger* logger,
                                             const core::VirtualFileSystem* vfs)
    : settings_(settings),
      ui_(ui),
      logger_(logger),
      vfs_(vfs),
      service_ref_(std::make_shared<std::atomic<NativeMenuService*>>(this)) {}

NativeMenuService::~NativeMenuService() {
    if (service_ref_) service_ref_->store(nullptr, std::memory_order_release);
    uninstall();
}

void NativeMenuService::log(ArkLogLevel level, std::string_view msg) const {
    if (logger_) logger_->log(level, "NativeMenu", msg);
}

bool NativeMenuService::install(const core::IBinaryImage& image, core::NativeHookRegistry& registry) {
    if (service_ref_) service_ref_->store(this, std::memory_order_release);
    registry_ = &registry;
    bindings_.set_from_image(image);
    host_base_ = bindings::has_baseline_game_layout(image) ? image.base_address() : 0;

    if (host_base_ == 0 || !registry.is_code_patching_available()) {
        log(ARK_LOG_INFO, "NativeMenuService inline hooks skipped (host/Houdini/safe mode)");
        return false;
    }

    auto bind_helper = [&](const core::VerifiedEntry& entry, uintptr_t& address) {
        address = registry.resolve_verified_entry(entry).value_or(0);
        return address != 0;
    };

    auto slots = std::make_unique<DetourSlots>();

    auto chain_hook = [&](const core::VerifiedEntry& entry, auto& lease, auto acquire_fn, int32_t prio) -> bool {
        lease = acquire_fn();
        if (!lease) {
            log(ARK_LOG_WARN, "Trampoline slot pool exhausted for " + std::string(entry.name));
            return false;
        }
        ArkHookResult res{};
        if (!registry.hook_inline_verified("ark:native_menu", entry, lease.fn_ptr(), prio, &res, lease.next_slot_sink())) {
            lease.release();
            log(ARK_LOG_WARN, "Failed to chain hook " + std::string(entry.name));
            return false;
        }
        hook_handles_.push_back(res.handle);
        return true;
    };

    /* 1. Native SettingsLayerV2 page/1504B row factory hooks */
    const bool helpers_settings_ok =
        bind_helper(NativeMenuSignatures::kSettingsRowFactory, settings_row_factory_) &&
        bind_helper(NativeMenuSignatures::kSettingsTabContent, settings_tab_content_) &&
        bind_helper(NativeMenuSignatures::kSettingsVecPushBack, settings_vec_push_back_) &&
        bind_helper(GameplayHotRebuildSignatures::kRefRelease, ref_release_);
    if (helpers_settings_ok) {
        const bool ok_create = chain_hook(NativeMenuSignatures::kSettingsCreate,
                                          slots->settings_create,
                                          [this] { return SettingsCreatePool::acquire(this); }, 10);
        const bool ok_title = chain_hook(NativeMenuSignatures::kSettingsTabTitle,
                                         slots->tab_title,
                                         [this] { return TabTitlePool::acquire(this); }, 10);
        const bool ok_append = chain_hook(NativeMenuSignatures::kSettingsPageAppend,
                                          slots->page_append,
                                          [this] { return PageAppendPool::acquire(this); }, 10);
        native_settings_hooked_ = ok_create && ok_title && ok_append;
    }

    /* Native PauseOverlay factory and verified button helpers. */
    const bool helpers_pause_ok =
        bind_helper(NativeMenuSignatures::kButtonCreate, button_create_) &&
        bind_helper(NativeMenuSignatures::kButtonSetTitleText, button_set_title_text_) &&
        bind_helper(NativeMenuSignatures::kButtonSetTitleFontName, button_set_title_font_name_) &&
        bind_helper(NativeMenuSignatures::kButtonSetTitleFontSize, button_set_title_font_size_) &&
        bind_helper(NativeMenuSignatures::kWidgetUpdateSizeAndPosition, widget_update_size_pos_) &&
        bind_helper(NativeMenuSignatures::kWidgetAddTouchListener, widget_add_touch_listener_);
    if (helpers_pause_ok) {
        const bool ok_overlay = chain_hook(NativeMenuSignatures::kPauseOverlayCtor,
                                           slots->pause_overlay,
                                           [this] { return PauseOverlayPool::acquire(this); }, 10);
        pause_overlay_hooked_ = ok_overlay;
    }

    slots_ = std::move(slots);

    log(ARK_LOG_INFO, "Installed native menu hooks (settings=" +
                          std::to_string(native_settings_hooked_ ? 1 : 0) +
                          " pause=" + std::to_string(pause_overlay_hooked_ ? 1 : 0) + ")");
    return native_settings_hooked_ || pause_overlay_hooked_;
}

void NativeMenuService::uninstall() {
    if (service_ref_) service_ref_->store(nullptr, std::memory_order_release);
    {
        std::lock_guard lock(mutex_);
        restore_dialog_index_relocation();
    }
    if (registry_) {
        for (uint64_t h : hook_handles_) {
            registry_->unhook(h, "ark:native_menu");
        }
    }
    hook_handles_.clear();
    slots_.reset();
    native_settings_hooked_ = false;
    pause_overlay_hooked_ = false;
    settings_row_factory_ = 0;
    settings_tab_content_ = 0;
    settings_vec_push_back_ = 0;
    ref_release_ = 0;
    button_create_ = 0;
    button_set_title_text_ = 0;
    button_set_title_font_name_ = 0;
    button_set_title_font_size_ = 0;
    widget_update_size_pos_ = 0;
    widget_add_touch_listener_ = 0;
    host_base_ = 0;
    registry_ = nullptr;
}

bool NativeMenuService::apply_dialog_index_relocation(int32_t extra_tabs) {
    extra_tabs = std::clamp(extra_tabs, 0, 6);
    const int32_t current = patched_extra_tabs_.load(std::memory_order_acquire);
    if (current == extra_tabs) return true;
    if (host_base_ == 0) {
        patched_extra_tabs_.store(extra_tabs, std::memory_order_release);
        return true;
    }
    const auto& nm = bindings_.get().native_menu;
    if (nm.auto_cal_audio_idx_word_rva == 0 || nm.perf_visual_idx_word_rva == 0 ||
        nm.perf_visual_page_ptr_word_rva == 0 || nm.auto_cal_audio_idx_orig_word == 0 ||
        nm.perf_visual_idx_orig_word == 0 || nm.perf_visual_page_ptr_orig_word == 0) {
        return false;
    }
    // Derive shifted ARM64 MOVZ/LDR immediate encodings relative to the profile's stock words
    // so register allocation or base tab index shifts stay profile-driven.
    auto shift_movz_imm = [](uint32_t base_word, int32_t delta) -> uint32_t {
        const uint32_t base_imm = (base_word >> 5) & 0xFFFFu;
        const uint32_t next_imm = (base_imm + static_cast<uint32_t>(delta)) & 0xFFFFu;
        return (base_word & ~(0xFFFFu << 5)) | (next_imm << 5);
    };
    auto shift_ldr64_imm = [](uint32_t base_word, int32_t delta) -> uint32_t {
        const uint32_t base_imm = (base_word >> 10) & 0xFFFu;
        const uint32_t next_imm = (base_imm + static_cast<uint32_t>(delta)) & 0xFFFu;
        return (base_word & ~(0xFFFu << 10)) | (next_imm << 10);
    };

    const uintptr_t a0 = host_base_ + nm.auto_cal_audio_idx_word_rva;
    const uintptr_t a1 = host_base_ + nm.perf_visual_idx_word_rva;
    const uintptr_t a2 = host_base_ + nm.perf_visual_page_ptr_word_rva;

    // Resolve pristine base instruction words from the loaded binary when available so
    // register-allocation differences across platforms (e.g. iOS x8 vs Android x19) work seamlessly.
    auto resolve_base_word = [&](uintptr_t addr, uint32_t fallback, bool is_ldr) -> uint32_t {
        if (current == 0 && registry_) {
            uint32_t live = 0;
            if (registry_->read_pristine_bytes(addr, reinterpret_cast<uint8_t*>(&live), sizeof(live))) {
                const bool valid = is_ldr ? ((live & 0xFFC00000u) == 0xF9400000u)
                                          : ((live & 0xFFE00000u) == 0x52800000u);
                if (valid) return live;
            }
        }
        return fallback;
    };
    if (base_word_0_ == 0) base_word_0_ = resolve_base_word(a0, nm.auto_cal_audio_idx_orig_word, false);
    if (base_word_1_ == 0) base_word_1_ = resolve_base_word(a1, nm.perf_visual_idx_orig_word, false);
    if (base_word_2_ == 0) base_word_2_ = resolve_base_word(a2, nm.perf_visual_page_ptr_orig_word, true);

    const uint32_t cur_w0 = shift_movz_imm(base_word_0_, current);
    const uint32_t cur_w1 = shift_movz_imm(base_word_1_, current);
    const uint32_t cur_w2 = shift_ldr64_imm(base_word_2_, current);

    const uint32_t new_w0 = shift_movz_imm(base_word_0_, extra_tabs);
    const uint32_t new_w1 = shift_movz_imm(base_word_1_, extra_tabs);
    const uint32_t new_w2 = shift_ldr64_imm(base_word_2_, extra_tabs);

    const core::CodeWordChange changes[] = {{a0, cur_w0, new_w0}, {a1, cur_w1, new_w1}, {a2, cur_w2, new_w2}};
    if (!registry_ || !registry_->replace_code_words(changes)) return false;
    patched_extra_tabs_.store(extra_tabs, std::memory_order_release);
    return true;
}

void NativeMenuService::restore_dialog_index_relocation() {
    (void)apply_dialog_index_relocation(0);
}

bool NativeMenuService::enable_native_settings_pages(bool enable) {
    native_settings_enabled_.store(enable, std::memory_order_release);
    if (!enable) {
        std::lock_guard lock(mutex_);
        restore_dialog_index_relocation();
    }
    return true;
}

std::vector<NativeMenuService::NativeSettingsTabPlan>
NativeMenuService::collect_extra_settings_tabs() const {
    std::vector<NativeSettingsTabPlan> plan;
    if (!settings_) return plan;

    const auto cats = settings_->categories();
    for (const auto& cat : cats) {
        if (cat.id == "gameplay" || cat.id == "audio" || cat.id == "visual") continue;
        if (settings_->items_in_category(cat.id).empty()) continue;
        plan.push_back(NativeSettingsTabPlan{cat.id, cat.label.empty() ? cat.id : cat.label});
        if (plan.size() >= 4) break;
    }
    return plan;
}

void NativeMenuService::handle_settings_create_pre() {
    extra_tabs_appended_this_open_.store(false, std::memory_order_release);
    std::lock_guard lock(mutex_);
    active_tab_plan_.clear();

    if (!native_settings_enabled_.load(std::memory_order_acquire) || !native_settings_hooked_) {
        restore_dialog_index_relocation();
        return;
    }

    active_tab_plan_ = collect_extra_settings_tabs();
    if (!apply_dialog_index_relocation(static_cast<int32_t>(active_tab_plan_.size()))) {
        log(ARK_LOG_WARN, "Settings dialog index relocation failed; skipping native extra tabs");
        active_tab_plan_.clear();
    }
}

void NativeMenuService::handle_settings_tab_title_post(const void* context, uintptr_t caller_addr) {
    if (!native_settings_enabled_.load(std::memory_order_acquire) || host_base_ == 0) return;
    if (caller_addr < host_base_ ||
        (caller_addr - host_base_) != bindings_.get().native_menu.gameplay_title_return_rva) {
        return;
    }

    std::vector<NativeSettingsTabPlan> plan;
    {
        std::lock_guard lock(mutex_);
        plan = active_tab_plan_;
    }
    if (plan.empty()) return;

    auto orig_title = slots_ ? slots_->tab_title.load_next() : nullptr;
    if (!orig_title) return;
    for (const auto& tab : plan) {
        RawHostString title_str(tab.label);
        orig_title(context, &title_str);
    }
}

int32_t NativeMenuService::eval_row_getter(const std::string& item_id,
                                               bool is_action,
                                               bool is_slider,
                                               int32_t slider_steps) const {
    if (is_action || !settings_) return 0;
    if (is_slider) {
        const auto snaps = settings_->all_item_snapshots();
        for (const auto& s : snaps) {
            if (s.spec.id == item_id) {
                const float span = s.spec.max_value - s.spec.min_value;
                if (span <= 0.0f) return 0;
                const float norm = std::clamp((s.cur_float - s.spec.min_value) / span, 0.0f, 1.0f);
                return static_cast<int32_t>(std::lround(norm * static_cast<float>(slider_steps)));
            }
        }
        return 0;
    }
    return settings_->get_option(item_id).value_or(0);
}

void NativeMenuService::eval_row_setter(const std::string& item_id,
                                            bool is_action,
                                            bool is_slider,
                                            int32_t slider_steps,
                                            int32_t option_index) {
    if (!settings_) return;
    if (is_action) {
        (void)settings_->trigger_action(item_id);
        return;
    }
    if (is_slider) {
        const auto snaps = settings_->all_item_snapshots();
        for (const auto& s : snaps) {
            if (s.spec.id == item_id) {
                const int32_t clamped = std::clamp(option_index, 0, std::max(1, slider_steps));
                const float t = static_cast<float>(clamped) / static_cast<float>(std::max(1, slider_steps));
                const float val = s.spec.min_value + t * (s.spec.max_value - s.spec.min_value);
                (void)settings_->set_float(item_id, val);
                return;
            }
        }
        return;
    }
    (void)settings_->set_option(item_id, option_index);
}

void* NativeMenuService::build_native_settings_row(const std::string& item_id) {
    if (!settings_ || !settings_row_factory_) return nullptr;
    const auto snaps = settings_->all_item_snapshots();
    const SettingItemSpec* found = nullptr;
    for (const auto& s : snaps) {
        if (s.spec.id == item_id) {
            found = &s.spec;
            break;
        }
    }
    if (!found) return nullptr;

    auto* payload = new RowPayload(service_ref_);
    payload->item_id = found->id;
    payload->is_action = (found->type == SettingControlType::ActionButton);
    payload->is_slider = (found->type == SettingControlType::Slider);
    payload->slider_steps = 10;

    // Both getter and setter hold intrusive references to `payload`; Cocos2d-x's
    // std::function copy_into/destroy callbacks manage lifetime independently of
    // SettingsLayerV2 open/close cycles.
    ScopedNativeFunctionStore getter(&kRowGetterVt, payload);
    payload->add_ref();
    ScopedNativeFunctionStore setter(&kRowSetterVt, payload);

    const std::string title_storage = found->title;
    const std::string desc_storage = found->description;
    const std::string empty_storage;
    std::vector<std::string> option_strings;

    if (found->type == SettingControlType::ActionButton) {
        const std::string lbl = found->options.empty() ? "执行" : found->options.front();
        option_strings = {lbl, lbl};
    } else if (found->type == SettingControlType::Slider) {
        char buf[32]{};
        for (int i = 0; i <= payload->slider_steps; ++i) {
            const float t = static_cast<float>(i) / static_cast<float>(payload->slider_steps);
            const float v = found->min_value + t * (found->max_value - found->min_value);
            std::snprintf(buf, sizeof(buf), "%.2f", static_cast<double>(v));
            option_strings.emplace_back(buf);
        }
    } else {
        option_strings = found->options.empty()
                             ? std::vector<std::string>{"OFF", "ON"}
                             : found->options;
    }

    std::vector<RawHostString> option_raws;
    option_raws.reserve(option_strings.size());
    for (const auto& opt : option_strings) {
        option_raws.emplace_back(opt);
    }

    RawHostString raw_title(title_storage);
    RawHostString raw_desc(desc_storage);
    RawHostString raw_empty(empty_storage);
    RawHostVector raw_opts{
        option_raws.data(),
        option_raws.data() + option_raws.size(),
        option_raws.data() + option_raws.size()};

    using RowFactoryFn = void* (*)(const void*, const void*, const void*, const void*,
                                   const void*, const void*, int32_t);
    auto factory = reinterpret_cast<RowFactoryFn>(settings_row_factory_);
    return factory(&raw_title, &raw_desc, &raw_empty, &setter.store, &raw_opts, &getter.store, 0);
}

void* NativeMenuService::build_native_settings_page(const std::string& category_id) {
    if (!settings_ || !settings_vec_push_back_ || !settings_tab_content_ || !ref_release_) return nullptr;
    const auto items = settings_->items_in_category(category_id);
    if (items.empty()) return nullptr;

    RawHostVector rows{nullptr, nullptr, nullptr};
    auto push_back = reinterpret_cast<void (*)(void*, void*)>(
        settings_vec_push_back_);
    for (const auto& item : items) {
        if (void* row = build_native_settings_row(item.id)) {
            push_back(&rows, row);
        }
    }
    auto free_host_buf = [](void* p) {
        if (!p) return;
        if (auto del = bindings::GameStdStringBridge::bound_delete_fn()) del(p);
        else ::operator delete(p);
    };
    if (!rows.begin || rows.begin == rows.end) {
        free_host_buf(rows.begin);
        return nullptr;
    }

    auto tab_create = reinterpret_cast<void* (*)(void**)>(
        settings_tab_content_);
    void* page = nullptr;
    {
        ScopedSettingsTabHookBypass bypass;
        page = tab_create(reinterpret_cast<void**>(&rows));
    }

    auto ref_release = reinterpret_cast<void (*)(void*)>(
        ref_release_);
    for (auto** p = static_cast<void**>(rows.begin); p != static_cast<void**>(rows.end); ++p) {
        if (*p) ref_release(*p);
    }
    free_host_buf(rows.begin);
    return page;
}

void NativeMenuService::handle_settings_page_append_post(void* page_view, uintptr_t caller_addr) {
    if (!native_settings_enabled_.load(std::memory_order_acquire) || host_base_ == 0 || !page_view) return;
    if (caller_addr < host_base_ ||
        (caller_addr - host_base_) != bindings_.get().native_menu.gameplay_page_return_rva) {
        return;
    }
    if (extra_tabs_appended_this_open_.exchange(true, std::memory_order_acq_rel)) return;

    std::vector<NativeSettingsTabPlan> plan;
    {
        std::lock_guard lock(mutex_);
        plan = active_tab_plan_;
    }
    auto orig_append = slots_ ? slots_->page_append.load_next() : nullptr;
    if (!orig_append) return;

    for (const auto& tab : plan) {
        if (void* page = build_native_settings_page(tab.category_id)) {
            orig_append(page_view, page);
        }
    }
}

void NativeMenuService::sync_pause_overlay_buttons_locked(void* overlay) {
    if (!overlay || !button_create_ || !button_set_title_text_ ||
        !button_set_title_font_name_ || !button_set_title_font_size_ ||
        !widget_update_size_pos_ || !widget_add_touch_listener_) {
        return;
    }
    const auto& b = bindings_.get();
    const bindings::PauseOverlayView po(overlay, b);
    void* overlay_root = po.overlay_root().raw();
    void* resume_btn   = po.resume_button().raw();
    void* retry_btn    = po.retry_button().raw();
    void* quit_btn     = po.quit_button().raw();
    if (!overlay_root || !resume_btn || !retry_btn || !quit_btn) return;

    using UpdateSizeAndPosFn = void (*)(void*, const float*);
    using ButtonCreateFn = void* (*)(const void*, const void*, const void*, int32_t);
    using SetTitleTextFn = void (*)(void*, const void*);
    using SetTitleFontNameFn = void (*)(void*, const void*);
    using SetTitleFontSizeFn = void (*)(void*, float);

    const std::string kNormalPath = "layouts/1080/pause/button.png";
    const std::string kPressedPath = "layouts/1080/pause/button_pressed.png";
    const std::string kEmptyPath;
    std::string manager_bundled_font;
    if (vfs_) {
        static constexpr std::string_view kManagerFonts[] = {
            "ark.mod_manager/Fonts/L2-Semibold.ttf",
            "ark.mod_manager/Fonts/NotoSansCJKtc-Regular.otf",
        };
        for (const auto vpath : kManagerFonts) {
            const auto res = vfs_->resolve(vpath);
            if (res && res->owner_mod_id == "ark.mod_manager" && !res->is_virtual_alias) {
                manager_bundled_font = res->host_path;
                break;
            }
        }
    }
    const bool vfs_has_semibold_font =
        manager_bundled_font.empty() && vfs_ && vfs_->resolve("Fonts/L2-Semibold.ttf").has_value();
    const bool vfs_has_regular_font =
        manager_bundled_font.empty() && !vfs_has_semibold_font && vfs_ && vfs_->resolve("Fonts/L2-Regular.ttf").has_value();

    auto btn_create = reinterpret_cast<ButtonCreateFn>(button_create_);
    auto set_title = reinterpret_cast<SetTitleTextFn>(button_set_title_text_);
    auto set_font  = reinterpret_cast<SetTitleFontNameFn>(button_set_title_font_name_);
    auto set_fsize = reinterpret_cast<SetTitleFontSizeFn>(button_set_title_font_size_);
    auto update_size_pos = reinterpret_cast<UpdateSizeAndPosFn>(widget_update_size_pos_);
    auto add_touch = reinterpret_cast<WidgetAddTouchFn>(widget_add_touch_listener_);

    // Attach injected buttons to the exact parent holding the stock pause buttons
    // (retry_btn's parent) so coordinates & inherited transforms match 1:1.
    const bindings::CocosWidgetView retry_widget(retry_btn, b);
    void* button_parent = retry_widget.get_parent();
    if (!button_parent) button_parent = overlay_root;

    const float retry_custom_w = retry_widget.custom_size_width_field();
    const float retry_custom_h = retry_widget.custom_size_height_field();
    const uint8_t retry_ignore_size = retry_widget.ignore_content_adapt_field();
    const float retry_scale = retry_widget.scale_x();
    const float* parent_size = reinterpret_cast<const float*>(
        static_cast<const uint8_t*>(button_parent) + b.cocos_node.content_size_offset);

    for (const auto& spec : pause_buttons_) {
        const bool already = std::any_of(injected_pause_btns_.begin(), injected_pause_btns_.end(),
                                         [&](const InjectedPauseBtn& bt) { return bt.handle == spec.handle; });
        if (already) continue;

        RawHostString rn(kNormalPath), rp(kPressedPath), re(kEmptyPath);
        void* btn = btn_create(&rn, &rp, &re, 0);
        if (!btn) continue;

        RawHostString rlbl(spec.label_utf8);
        set_title(btn, &rlbl);
        // Prefer the built-in Mod Manager's bundled SemiBold CJK font via its scoped
        // host path so external 7.3.1 subsetted Fonts/* overlays cannot shadow it, and Cocos's
        // CCLabelCustomRenderSize (0.5x supersampled TTF scale) draws at exact 39pt matching
        // Arcaea's localized stock PauseOverlay buttons.
        const bool has_non_ascii = contains_non_ascii_utf8(spec.label_utf8);
        const std::string primary_font =
            !manager_bundled_font.empty()
                ? manager_bundled_font
                : (vfs_has_semibold_font
                       ? std::string("Fonts/L2-Semibold.ttf")
                       : (vfs_has_regular_font
                              ? std::string("Fonts/L2-Regular.ttf")
                              : (has_non_ascii ? std::string("Fonts/L2-Semibold.ttf")
                                               : std::string("Fonts/L2-Regular.ttf"))));
        {
            RawHostString rfnt(primary_font);
            set_font(btn, &rfnt);
            set_fsize(btn, 39.0f);
        }
        const bindings::CocosWidgetView btn_w(btn, b);
        if (void* title_lbl = btn_w.button_title_renderer()) {
            const bindings::CocosLabelView lbl(title_lbl, b);
            if (lbl.current_label_type_field() != bindings::CocosLabelView::kLabelTypeTtf) {
#if defined(__APPLE__) && defined(__MACH__)
                RawHostString rsys("PingFangSC-Regular");
#else
                RawHostString rsys("sans-serif");
#endif
                set_font(btn, &rsys);
                set_fsize(btn, 39.0f);
                const float lbl_scale = lbl.scale_x();
                const float sys_font_size =
                    (lbl_scale > 0.05f && lbl_scale < 0.99f) ? (39.0f / lbl_scale) : 39.0f;
                lbl.set_system_font_size(sys_font_size);
                lbl.request_system_font_refresh();
            }
        }

        auto* payload = new ButtonPayload(service_ref_);
        payload->handle = spec.handle;
        payload->button_id = spec.button_id;
        ScopedNativeFunctionStore btn_store(&kPauseBtnVt, payload);
        add_touch(btn, &btn_store.store);

        bindings::CocosNodeView(button_parent, b).add_child(btn);

        // Match stock button content size (404x107) and scale (0.6666) so the
        // drawn box is identical (269.33x71.33) and the 39pt title label inherits
        // the exact same 0.6666 scale as "返回"/"重试"/"退出".
        const bindings::CocosWidgetView btn_widget(btn, b);
        if (retry_custom_w > 10.0f && retry_custom_h > 10.0f) {
            btn_widget.set_custom_size_width_field(retry_custom_w);
            btn_widget.set_custom_size_height_field(retry_custom_h);
            btn_widget.set_ignore_content_adapt_field(retry_ignore_size);
            update_size_pos(btn, parent_size);
        }
        if (retry_scale > 0.05f && retry_scale < 4.0f) {
            btn_widget.set_scale(retry_scale);
        }
        if (void* title_lbl = btn_widget.button_title_renderer()) {
            const auto csz = btn_widget.content_size_field();
            if (csz.x > 1.0f && csz.y > 1.0f) {
                const bindings::CocosNodeView lbl_view(title_lbl, b);
                lbl_view.set_position_x(csz.x * 0.5f);
                lbl_view.set_position_y(csz.y * 0.5f);
            }
        }

        injected_pause_btns_.push_back(InjectedPauseBtn{spec.handle, btn});
    }

    std::vector<void*> all_btns = {resume_btn, retry_btn, quit_btn};
    for (const auto& inj : injected_pause_btns_) {
        if (inj.node) all_btns.push_back(inj.node);
    }

    const float vis_w = ui_ ? ui_->get_visible_size().x : 1280.0f;
    const float max_row_w = std::max(360.0f, vis_w - 96.0f);
    const float base_btn_w =
        (retry_custom_w > 10.0f && retry_scale > 0.05f) ? (retry_custom_w * retry_scale) : pause_base_button_width_;
    const float base_scale = (retry_scale > 0.05f && retry_scale < 4.0f) ? retry_scale : pause_base_scale_;
    const auto placements = compute_pause_button_row_layout(
        all_btns.size(), pause_base_center_x_, pause_base_y_,
        base_btn_w, pause_base_spacing_, base_scale, max_row_w);

    for (size_t i = 0; i < all_btns.size() && i < placements.size(); ++i) {
        const bindings::CocosNodeView btn_view(all_btns[i], b);
        btn_view.set_position_x(placements[i].x);
        btn_view.set_position_y(placements[i].y);
        if (placements[i].scale > 0.05f) {
            btn_view.set_scale(placements[i].scale);
        }
    }
}

void NativeMenuService::set_node_id_tagger(NodeIdTagger tagger) {
    std::lock_guard lock(mutex_);
    node_id_tagger_ = std::move(tagger);
}

std::vector<PauseButtonPlacement> NativeMenuService::compute_pause_button_row_layout(
    size_t count,
    float center_x,
    float y,
    float base_button_width,
    float base_spacing,
    float base_scale,
    float max_row_width) {
    std::vector<PauseButtonPlacement> out;
    if (count == 0) return out;
    const float w0 = std::max(32.0f, base_button_width);
    const float sc0 = (base_scale > 0.05f && base_scale < 8.0f) ? base_scale : 1.0f;
    const float gap0 = std::max(12.0f, base_spacing - w0);
    const float max_w = std::max(120.0f, max_row_width);

    const float natural_total =
        static_cast<float>(count) * w0 + static_cast<float>(count - 1) * gap0;
    float shrink = 1.0f;
    float eff_gap = gap0;
    if (natural_total > max_w + 0.01f) {
        const float min_gap = std::max(8.0f, std::min(gap0, max_w * 0.015f));
        const float avail_for_btns = max_w - static_cast<float>(count - 1) * min_gap;
        if (avail_for_btns > 32.0f) {
            shrink = std::clamp(avail_for_btns / (static_cast<float>(count) * w0), 0.35f, 1.0f);
            eff_gap = std::max(min_gap, (max_w - static_cast<float>(count) * w0 * shrink) /
                                            static_cast<float>(std::max<size_t>(1, count - 1)));
        } else {
            shrink = std::clamp(max_w / natural_total, 0.35f, 1.0f);
            eff_gap = std::max(6.0f, gap0 * shrink);
        }
    }

    const float eff_w = w0 * shrink;
    const float eff_scale = sc0 * shrink;
    const float step = eff_w + eff_gap;
    const float start_x = center_x - step * 0.5f * static_cast<float>(count - 1);

    out.reserve(count);
    for (size_t i = 0; i < count; ++i) {
        out.push_back(PauseButtonPlacement{
            start_x + step * static_cast<float>(i),
            y,
            eff_scale,
            eff_w,
        });
    }
    return out;
}

void NativeMenuService::set_blank_sandbox_mode(bool active) noexcept {
    blank_sandbox_mode_.store(active, std::memory_order_release);
}

void NativeMenuService::handle_pause_overlay_post(void* overlay) {
    if (!overlay || host_base_ == 0) return;

    const auto& b = bindings_.get();
    const bindings::PauseOverlayView po(overlay, b);
    void* overlay_root = po.overlay_root().raw();
    const auto resume_view = po.resume_button();
    const auto retry_view  = po.retry_button();
    const auto quit_view   = po.quit_button();

    if (overlay_root && resume_view && retry_view && quit_view && host_base_ != 0) {
        const float rx0 = resume_view.get_position_x();
        const float rx1 = retry_view.get_position_x();
        const float ry  = retry_view.get_position_y();
        const float spacing = std::abs(rx1 - rx0) > 10.0f ? std::abs(rx1 - rx0) : 260.0f;
        const float r_scale = retry_view.scale_x();
        const float r_w = retry_view.content_size_field().x;

        NodeIdTagger tagger;
        {
            std::lock_guard lock(mutex_);
            active_pause_overlay_ = overlay;
            pause_base_center_x_ = rx1;
            pause_base_y_ = ry;
            pause_base_spacing_ = spacing;
            if (r_scale > 0.05f && r_scale < 4.0f) pause_base_scale_ = r_scale;
            if (r_w > 10.0f) pause_base_button_width_ = r_w * pause_base_scale_;
            injected_pause_btns_.clear();
            tagger = node_id_tagger_;

            if (blank_sandbox_mode_.load(std::memory_order_acquire)) {
                // Blank sandbox: hide Resume & Retry and keep ONLY the centered Quit button immediately interactive!
                resume_view.set_visible(false);
                resume_view.set_enabled(false);
                retry_view.set_visible(false);
                retry_view.set_enabled(false);
                quit_view.set_visible(true);
                quit_view.set_enabled(true);
                quit_view.set_position_x(rx1);
                quit_view.set_position_y(ry);
                po.set_interactive(true);
                return;
            }

            if (!pause_buttons_.empty()) {
                sync_pause_overlay_buttons_locked(overlay);
            }
        }
        if (tagger) {
            void* btn_parent = retry_view.parent() ? retry_view.parent() : overlay_root;
            tagger(overlay_root, overlay, "ark:pause/root");
            tagger(btn_parent, overlay, "ark:pause/button-column");
            tagger(resume_view.raw(), overlay, "ark:pause/resume-button");
            tagger(retry_view.raw(), overlay, "ark:pause/retry-button");
            tagger(quit_view.raw(), overlay, "ark:pause/quit-button");
        }
    }

    ArkNodeHandle root_handle = kInvalidNodeHandle;
    if (ui_ && overlay_root) {
        root_handle = ui_->wrap_borrowed_node(overlay_root, overlay);
    }

    std::vector<PauseOverlayCallback> cbs;
    {
        std::lock_guard lock(mutex_);
        for (const auto& l : pause_overlay_listeners_) cbs.push_back(l.cb);
    }
    for (const auto& cb : cbs) {
        if (cb) cb(root_handle, overlay);
    }
}

void NativeMenuService::on_pause_overlay_exit(void* overlay) {
    std::lock_guard lock(mutex_);
    if (!overlay || active_pause_overlay_ == overlay) {
        active_pause_overlay_ = nullptr;
        injected_pause_btns_.clear();
    }
}

ArkNodeHandle NativeMenuService::pause_overlay_root() const {
    std::lock_guard lock(mutex_);
    if (!ui_ || !active_pause_overlay_) return kInvalidNodeHandle;
    const bindings::PauseOverlayView overlay(active_pause_overlay_, bindings_.get());
    void* root = overlay.overlay_root().raw();
    return root ? ui_->wrap_borrowed_node(root, active_pause_overlay_) : kInvalidNodeHandle;
}

void NativeMenuService::on_gameplay_exit() {
    blank_sandbox_mode_.store(false, std::memory_order_release);
    on_pause_overlay_exit(nullptr);
}

void NativeMenuService::dispatch_pause_button_click(uint64_t handle, const std::string& button_id) {
    PauseButtonCallback cb;
    {
        std::lock_guard lock(mutex_);
        for (const auto& b : pause_buttons_) {
            if (b.handle == handle) {
                cb = b.on_click;
                break;
            }
        }
    }
    if (cb) cb(button_id);
}

uint64_t NativeMenuService::on_pause_overlay(std::string owner_mod_id, PauseOverlayCallback cb) {
    if (!cb) return 0;
    std::lock_guard lock(mutex_);
    if (!ownership_.track(owner_mod_id, [this](std::string_view id) { unregister_mod(id); }, 620)) return 0;
    const uint64_t h = next_handle_++;
    pause_overlay_listeners_.push_back(PauseOverlayListener{h, std::move(owner_mod_id), core::owned_callback(std::move(cb))});
    return h;
}

bool NativeMenuService::unregister_pause_overlay(uint64_t handle) {
    std::lock_guard lock(mutex_);
    const auto before = pause_overlay_listeners_.size();
    pause_overlay_listeners_.erase(
        std::remove_if(pause_overlay_listeners_.begin(), pause_overlay_listeners_.end(),
                       [handle](const PauseOverlayListener& l) { return l.handle == handle && core::same_owner(l.owner); }),
        pause_overlay_listeners_.end());
    return pause_overlay_listeners_.size() != before;
}

uint64_t NativeMenuService::add_pause_button(std::string owner_mod_id,
                                                 std::string button_id,
                                                 std::string label_utf8,
                                                 PauseButtonCallback on_click) {
    if (button_id.empty() || label_utf8.empty() || !on_click) return 0;
    std::lock_guard lock(mutex_);
    if (!ownership_.track(owner_mod_id, [this](std::string_view id) { unregister_mod(id); }, 620)) return 0;
    const uint64_t h = next_handle_++;
    pause_buttons_.push_back(PauseButtonSpec{
        h, std::move(owner_mod_id), std::move(button_id), std::move(label_utf8), core::owned_callback(std::move(on_click))});
    if (active_pause_overlay_) {
        sync_pause_overlay_buttons_locked(active_pause_overlay_);
    }
    return h;
}

bool NativeMenuService::remove_pause_button(uint64_t handle) {
    std::lock_guard lock(mutex_);
    const auto before = pause_buttons_.size();
    pause_buttons_.erase(
        std::remove_if(pause_buttons_.begin(), pause_buttons_.end(),
                       [handle](const PauseButtonSpec& b) { return b.handle == handle && core::same_owner(b.owner); }),
        pause_buttons_.end());
    if (pause_buttons_.size() == before) return false;
    injected_pause_btns_.erase(
        std::remove_if(injected_pause_btns_.begin(), injected_pause_btns_.end(),
                       [&](const InjectedPauseBtn& inj) {
                           if (inj.handle != handle) return false;
                           if (active_pause_overlay_ && inj.node) {
                               bindings::CocosNodeView(inj.node, bindings_.get()).remove_from_parent_and_cleanup(true);
                           }
                           return true;
                       }),
        injected_pause_btns_.end());
    return pause_buttons_.size() != before;
}

void NativeMenuService::unregister_mod(std::string_view mod_id) {
    if (mod_id.empty()) return;
    std::lock_guard lock(mutex_);
    std::vector<uint64_t> removed_handles;
    for (const auto& b : pause_buttons_) {
        if (b.owner_mod_id == mod_id && b.owner == core::current_owner()) removed_handles.push_back(b.handle);
    }
    pause_overlay_listeners_.erase(
        std::remove_if(pause_overlay_listeners_.begin(), pause_overlay_listeners_.end(),
                       [mod_id](const PauseOverlayListener& l) { return l.owner_mod_id == mod_id && l.owner == core::current_owner(); }),
        pause_overlay_listeners_.end());
    pause_buttons_.erase(
        std::remove_if(pause_buttons_.begin(), pause_buttons_.end(),
                       [mod_id](const PauseButtonSpec& b) { return b.owner_mod_id == mod_id && b.owner == core::current_owner(); }),
        pause_buttons_.end());
    if (!removed_handles.empty()) {
        injected_pause_btns_.erase(
            std::remove_if(injected_pause_btns_.begin(), injected_pause_btns_.end(),
                           [&](const InjectedPauseBtn& inj) {
                               if (std::find(removed_handles.begin(), removed_handles.end(), inj.handle) ==
                                   removed_handles.end()) {
                                   return false;
                               }
                               if (active_pause_overlay_ && inj.node) {
                                   bindings::CocosNodeView(inj.node, bindings_.get()).remove_from_parent_and_cleanup(true);
                               }
                               return true;
                           }),
            injected_pause_btns_.end());
    }
}

NativeMenuStatus NativeMenuService::status() const {
    NativeMenuStatus st;
    st.native_settings_hooked = native_settings_hooked_;
    st.native_settings_enabled = native_settings_enabled_.load(std::memory_order_acquire);
    st.native_settings_extra_tabs = patched_extra_tabs_.load(std::memory_order_acquire);
    st.pause_overlay_hooked = pause_overlay_hooked_;
    return st;
}

} // namespace ark::runtime
