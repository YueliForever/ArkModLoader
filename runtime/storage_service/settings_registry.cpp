#include "storage_service/settings_registry.hpp"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdlib>
#include <fstream>
#include <sstream>

#include "ark/core/signature_resolver.hpp"
#include "cocos312/node_abi.hpp"
#include "data/atomic_document_store.hpp"

namespace ark::runtime {

namespace {

// Binary-verified signature of SettingsLayerTabContent::create (0x1338F00, callers 0x185c6c4/cd38/e054):
// takes a single 64-bit pointer `const cocos2d::Vector<SettingsLayerV2Widget*>*` in X0!
using SettingsTabCreateFn = void* (*)(const void* widgets_vec);

struct SettingsHookState {
    std::atomic<SettingsRegistry*> instance{nullptr};
    std::atomic<void* const*> next_tab_create{nullptr};
    std::atomic<int32_t> tab_counter{0};
};

SettingsHookState& settings_hook_state() {
    static SettingsHookState s;
    return s;
}

int& settings_tab_hook_bypass_depth() noexcept {
    static thread_local int depth = 0;
    return depth;
}

void* hooked_settings_tab_create(const void* widgets_vec) {
    auto& st = settings_hook_state();
    void* tab_node = nullptr;
    if (auto next = core::load_chained_next<SettingsTabCreateFn>(st.next_tab_create)) {
        tab_node = next(widgets_vec);
    }
    if (settings_tab_hook_bypass_depth() == 0) {
        if (auto* reg = st.instance.load(std::memory_order_acquire); reg && tab_node) {
            const int32_t idx = st.tab_counter.fetch_add(1, std::memory_order_relaxed) % 3;
            reg->notify_tab_created(tab_node, idx);
        }
    }
    return tab_node;
}

std::string mod_persist_key(std::string_view mod_id, std::string_view item_id) {
    std::string k;
    k.reserve(mod_id.size() + 1 + item_id.size());
    k.append(mod_id);
    k.push_back('|');
    k.append(item_id);
    return k;
}

} // namespace

ScopedSettingsTabHookBypass::ScopedSettingsTabHookBypass() noexcept { ++settings_tab_hook_bypass_depth(); }
ScopedSettingsTabHookBypass::~ScopedSettingsTabHookBypass() noexcept { --settings_tab_hook_bypass_depth(); }

SettingsRegistry::SettingsRegistry() {
    categories_ = {
        {"gameplay", "Gameplay", 10, SettingTarget::NativeSettings, {}},
        {"features", "Features", 20, SettingTarget::NativeSettings, {}},
        {"custom",   "Custom",   30, SettingTarget::NativeSettings, {}},
        {"audio",    "Audio",    40, SettingTarget::NativeSettings, {}},
        {"visual",   "Visual",   50, SettingTarget::NativeSettings, {}},
    };
}

bool SettingsRegistry::register_category(SettingCategorySpec category) {
    if (category.id.empty() || category.label.empty()) return false;
    std::lock_guard lock(mutex_);
    for (auto& c : categories_) {
        if (c.id == category.id) {
            c.label = std::move(category.label);
            c.order = category.order;
            return true;
        }
    }
    categories_.push_back(std::move(category));
    std::stable_sort(categories_.begin(), categories_.end(),
                     [](const SettingCategorySpec& a, const SettingCategorySpec& b) {
                         return a.order < b.order;
                     });
    return true;
}

bool SettingsRegistry::register_item(SettingItemSpec spec) {
    if (spec.id.empty() || spec.category.empty() || spec.title.empty()) return false;
    if (spec.type == SettingControlType::Toggle && spec.options.empty()) {
        spec.options = {"Off", "On"};
    }
    if (!std::isfinite(spec.min_value)) spec.min_value = 0.0f;
    if (!std::isfinite(spec.max_value)) spec.max_value = 1.0f;
    if (spec.min_value > spec.max_value) {
        std::swap(spec.min_value, spec.max_value);
    }
    if (!std::isfinite(spec.default_float)) {
        spec.default_float = spec.min_value;
    }

    std::lock_guard lock(mutex_);
    // Auto-create category if mod specified a custom category id
    bool cat_exists = false;
    for (const auto& c : categories_) {
        if (c.id == spec.category) {
            cat_exists = true;
            break;
        }
    }
    if (!cat_exists) {
        categories_.push_back(
            SettingCategorySpec{spec.category, spec.category, 100, SettingTarget::NativeSettings, {}});
    }

    const int32_t max_idx = std::max<int32_t>(0, static_cast<int32_t>(spec.options.size()) - 1);
    StoredItem item;
    item.cur_option = std::clamp(spec.default_option, 0, max_idx);
    item.cur_float = std::clamp(spec.default_float, spec.min_value, spec.max_value);
    item.cur_text = spec.default_text;
    if (spec.type == SettingControlType::Toggle) {
        if (auto pit = persisted_options_.find(spec.id); pit != persisted_options_.end()) {
            item.cur_option = std::clamp(pit->second, 0, max_idx);
        }
    } else if (spec.type == SettingControlType::Slider) {
        if (auto pit = persisted_floats_.find(spec.id); pit != persisted_floats_.end() && std::isfinite(pit->second)) {
            item.cur_float = std::clamp(pit->second, spec.min_value, spec.max_value);
        }
    } else if (spec.type == SettingControlType::TextInput) {
        if (auto pit = persisted_texts_.find(spec.id); pit != persisted_texts_.end()) {
            item.cur_text = pit->second;
        }
    }
    item.spec = std::move(spec);

    for (auto& existing : items_) {
        if (existing.spec.id == item.spec.id) {
            // Preserve persisted current value on re-registration (re-clamped to updated bounds)
            item.cur_option = std::clamp(existing.cur_option, 0, max_idx);
            item.cur_float = std::clamp(existing.cur_float, item.spec.min_value, item.spec.max_value);
            if (item.spec.type == SettingControlType::TextInput) {
                item.cur_text = existing.cur_text;
            }
            existing = std::move(item);
            return true;
        }
    }
    items_.push_back(std::move(item));
    return true;
}

bool SettingsRegistry::update_item(SettingItemSpec spec) {
    if (spec.id.empty()) return false;
    std::lock_guard lock(mutex_);
    auto it = std::find_if(items_.begin(), items_.end(),
                           [&](const StoredItem& s) { return s.spec.id == spec.id; });
    if (it == items_.end()) return false;
    if (!spec.title.empty()) it->spec.title = std::move(spec.title);
    if (!spec.description.empty() || spec.type == SettingControlType::TextDisplay) {
        it->spec.description = std::move(spec.description);
    }
    if (!spec.category.empty()) it->spec.category = std::move(spec.category);
    if (!spec.options.empty()) {
        it->spec.options = std::move(spec.options);
        const int32_t max_idx = std::max<int32_t>(0, static_cast<int32_t>(it->spec.options.size()) - 1);
        it->cur_option = std::clamp(it->cur_option, 0, max_idx);
    }
    if (!spec.default_text.empty() || it->spec.type == SettingControlType::TextDisplay) {
        it->spec.default_text = spec.default_text;
        it->cur_text = std::move(spec.default_text);
    }
    if (!spec.hint.empty()) it->spec.hint = std::move(spec.hint);
    if (!spec.submenu_id.empty()) it->spec.submenu_id = std::move(spec.submenu_id);
    if (!spec.target_submenu_id.empty()) it->spec.target_submenu_id = std::move(spec.target_submenu_id);
    if (spec.on_option_changed) it->spec.on_option_changed = std::move(spec.on_option_changed);
    if (spec.on_float_changed) it->spec.on_float_changed = std::move(spec.on_float_changed);
    if (spec.on_action) it->spec.on_action = std::move(spec.on_action);
    if (spec.on_text_changed) it->spec.on_text_changed = std::move(spec.on_text_changed);
    return true;
}

bool SettingsRegistry::unregister_item(std::string_view item_id) {
    if (item_id.empty()) return false;
    std::lock_guard lock(mutex_);
    const size_t before = items_.size();
    items_.erase(
        std::remove_if(items_.begin(), items_.end(),
                       [&](const StoredItem& s) { return s.spec.id == item_id; }),
        items_.end());
    return items_.size() != before;
}

size_t SettingsRegistry::clear_items(std::string_view owner_mod_id,
                                     std::string_view category,
                                     std::string_view submenu_id) {
    std::lock_guard lock(mutex_);
    const size_t before = items_.size();
    items_.erase(
        std::remove_if(items_.begin(), items_.end(),
                       [&](const StoredItem& s) {
                           if (!owner_mod_id.empty() && s.spec.owner_mod_id != owner_mod_id) return false;
                           if (!category.empty() && s.spec.category != category) return false;
                           if (!submenu_id.empty() && s.spec.submenu_id != submenu_id) return false;
                           return true;
                       }),
        items_.end());
    return before - items_.size();
}

void SettingsRegistry::unregister_callback_owner(std::string_view callback_owner_id) {
    if (callback_owner_id.empty()) return;
    std::lock_guard lock(mutex_);
    items_.erase(
        std::remove_if(items_.begin(), items_.end(),
                       [&](const StoredItem& s) { return s.spec.callback_owner_id == callback_owner_id; }),
        items_.end());
}

void SettingsRegistry::unregister_mod(std::string_view mod_id) {
    std::lock_guard lock(mutex_);
    items_.erase(
        std::remove_if(items_.begin(), items_.end(),
                       [&](const StoredItem& s) { return s.spec.owner_mod_id == mod_id; }),
        items_.end());
    change_subs_.erase(
        std::remove_if(change_subs_.begin(), change_subs_.end(),
                       [&](const ChangeSub& s) { return s.owner_mod_id == mod_id; }),
        change_subs_.end());
    mod_items_.erase(
        std::remove_if(mod_items_.begin(), mod_items_.end(),
                       [&](const StoredItem& s) { return s.spec.owner_mod_id == mod_id; }),
        mod_items_.end());
    mod_categories_.erase(
        std::remove_if(mod_categories_.begin(), mod_categories_.end(),
                       [&](const SettingCategorySpec& c) { return c.owner_mod_id == mod_id; }),
        mod_categories_.end());
    mod_change_subs_.erase(
        std::remove_if(mod_change_subs_.begin(), mod_change_subs_.end(),
                       [&](const ChangeSub& s) { return s.owner_mod_id == mod_id; }),
        mod_change_subs_.end());
}

std::vector<SettingCategorySpec> SettingsRegistry::categories() const {
    std::lock_guard lock(mutex_);
    return categories_;
}

std::vector<SettingItemSpec> SettingsRegistry::items_in_category(std::string_view category_id) const {
    std::lock_guard lock(mutex_);
    std::vector<SettingItemSpec> out;
    for (const auto& it : items_) {
        if (it.spec.category == category_id) {
            out.push_back(it.spec);
        }
    }
    return out;
}

std::vector<SettingItemSnapshot> SettingsRegistry::all_item_snapshots(std::string_view category_filter) const {
    std::lock_guard lock(mutex_);
    std::vector<SettingItemSnapshot> out;
    for (const auto& it : items_) {
        if (category_filter.empty() || it.spec.category == category_filter) {
            out.push_back(SettingItemSnapshot{it.spec, it.cur_option, it.cur_float, it.cur_text});
        }
    }
    return out;
}

std::vector<SettingItemSnapshot> SettingsRegistry::all_item_snapshots_in_submenu(
    std::string_view category_filter, std::string_view submenu_id) const {
    std::lock_guard lock(mutex_);
    std::vector<SettingItemSnapshot> out;
    for (const auto& it : items_) {
        if (it.spec.submenu_id == submenu_id &&
            (category_filter.empty() || it.spec.category == category_filter)) {
            out.push_back(SettingItemSnapshot{it.spec, it.cur_option, it.cur_float, it.cur_text});
        }
    }
    return out;
}

uint64_t SettingsRegistry::add_change_listener(std::string mod_id,
                                               std::string item_id,
                                               SettingChangeListener listener) {
    if (!listener) return 0;
    std::lock_guard lock(mutex_);
    const uint64_t id = next_change_sub_id_++;
    change_subs_.push_back(ChangeSub{id, std::move(mod_id), std::move(item_id), std::move(listener)});
    return id;
}

void SettingsRegistry::remove_change_listener(uint64_t id) {
    std::lock_guard lock(mutex_);
    change_subs_.erase(
        std::remove_if(change_subs_.begin(), change_subs_.end(),
                       [&](const ChangeSub& s) { return s.id == id; }),
        change_subs_.end());
    mod_change_subs_.erase(
        std::remove_if(mod_change_subs_.begin(), mod_change_subs_.end(),
                       [&](const ChangeSub& s) { return s.id == id; }),
        mod_change_subs_.end());
}

void SettingsRegistry::set_persistence_path(std::string path) {
    std::lock_guard lock(mutex_);
    persistence_path_ = std::move(path);
}

bool SettingsRegistry::set_option(std::string_view item_id, int32_t option_index) {
    std::function<void(int32_t)> cb;
    std::vector<SettingChangeListener> listeners;
    std::string persist_path;
    int32_t clamped = 0;
    float cur_f = 0.0f;
    {
        std::lock_guard lock(mutex_);
        auto it = std::find_if(items_.begin(), items_.end(),
                               [&](const StoredItem& s) { return s.spec.id == item_id; });
        if (it == items_.end() || it->spec.type != SettingControlType::Toggle) return false;
        const int32_t max_idx = static_cast<int32_t>(it->spec.options.size()) - 1;
        clamped = std::clamp(option_index, 0, std::max(0, max_idx));
        it->cur_option = clamped;
        persisted_options_[it->spec.id] = clamped;
        cur_f = it->cur_float;
        cb = it->spec.on_option_changed;
        persist_path = persistence_path_;
        for (const auto& sub : change_subs_) {
            if (sub.cb && (sub.item_id.empty() || sub.item_id == item_id)) {
                listeners.push_back(sub.cb);
            }
        }
    }
    if (!persist_path.empty()) {
        save_to_file(persist_path);
    }
    if (cb) cb(clamped);
    for (const auto& l : listeners) l(item_id, clamped, cur_f);
    return true;
}

std::optional<int32_t> SettingsRegistry::get_option(std::string_view item_id) const {
    std::lock_guard lock(mutex_);
    auto it = std::find_if(items_.begin(), items_.end(),
                           [&](const StoredItem& s) { return s.spec.id == item_id; });
    if (it == items_.end() || it->spec.type != SettingControlType::Toggle) return std::nullopt;
    return it->cur_option;
}

bool SettingsRegistry::set_float(std::string_view item_id, float value) {
    if (!std::isfinite(value)) return false;
    std::function<void(float)> cb;
    std::vector<SettingChangeListener> listeners;
    std::string persist_path;
    float clamped = value;
    int32_t cur_opt = 0;
    {
        std::lock_guard lock(mutex_);
        auto it = std::find_if(items_.begin(), items_.end(),
                               [&](const StoredItem& s) { return s.spec.id == item_id; });
        if (it == items_.end() || it->spec.type != SettingControlType::Slider) return false;
        clamped = std::clamp(value, it->spec.min_value, it->spec.max_value);
        it->cur_float = clamped;
        persisted_floats_[it->spec.id] = clamped;
        cur_opt = it->cur_option;
        cb = it->spec.on_float_changed;
        persist_path = persistence_path_;
        for (const auto& sub : change_subs_) {
            if (sub.cb && (sub.item_id.empty() || sub.item_id == item_id)) {
                listeners.push_back(sub.cb);
            }
        }
    }
    if (!persist_path.empty()) {
        save_to_file(persist_path);
    }
    if (cb) cb(clamped);
    for (const auto& l : listeners) l(item_id, cur_opt, clamped);
    return true;
}

std::optional<float> SettingsRegistry::get_float(std::string_view item_id) const {
    std::lock_guard lock(mutex_);
    auto it = std::find_if(items_.begin(), items_.end(),
                           [&](const StoredItem& s) { return s.spec.id == item_id; });
    if (it == items_.end() || it->spec.type != SettingControlType::Slider) return std::nullopt;
    return it->cur_float;
}

bool SettingsRegistry::set_text(std::string_view item_id, std::string_view value) {
    std::function<void(const std::string&)> cb;
    std::vector<SettingChangeListener> listeners;
    std::string persist_path;
    std::string val_copy(value);
    int32_t cur_opt = 0;
    float cur_f = 0.0f;
    {
        std::lock_guard lock(mutex_);
        auto it = std::find_if(items_.begin(), items_.end(),
                               [&](const StoredItem& s) { return s.spec.id == item_id; });
        if (it == items_.end() ||
            (it->spec.type != SettingControlType::TextInput && it->spec.type != SettingControlType::TextDisplay)) {
            return false;
        }
        it->cur_text = val_copy;
        if (it->spec.type == SettingControlType::TextInput) {
            persisted_texts_[it->spec.id] = val_copy;
            persist_path = persistence_path_;
        }
        cur_opt = it->cur_option;
        cur_f = it->cur_float;
        cb = it->spec.on_text_changed;
        for (const auto& sub : change_subs_) {
            if (sub.cb && (sub.item_id.empty() || sub.item_id == item_id)) {
                listeners.push_back(sub.cb);
            }
        }
    }
    if (!persist_path.empty()) {
        save_to_file(persist_path);
    }
    if (cb) cb(val_copy);
    for (const auto& l : listeners) l(item_id, cur_opt, cur_f);
    return true;
}

std::optional<std::string> SettingsRegistry::get_text(std::string_view item_id) const {
    std::lock_guard lock(mutex_);
    auto it = std::find_if(items_.begin(), items_.end(),
                           [&](const StoredItem& s) { return s.spec.id == item_id; });
    if (it == items_.end() ||
        (it->spec.type != SettingControlType::TextInput && it->spec.type != SettingControlType::TextDisplay)) {
        return std::nullopt;
    }
    return it->cur_text;
}

bool SettingsRegistry::trigger_action(std::string_view item_id) {
    std::function<void()> cb;
    {
        std::lock_guard lock(mutex_);
        auto it = std::find_if(items_.begin(), items_.end(),
                               [&](const StoredItem& s) { return s.spec.id == item_id; });
        if (it == items_.end() ||
            (it->spec.type != SettingControlType::ActionButton &&
             it->spec.type != SettingControlType::TextInput &&
             it->spec.type != SettingControlType::Submenu)) {
            return false;
        }
        cb = it->spec.on_action;
    }
    if (cb) cb();
    return true;
}

bool SettingsRegistry::register_mod_category(std::string mod_id, SettingCategorySpec category) {
    if (mod_id.empty() || category.id.empty() || category.label.empty()) return false;
    category.target = SettingTarget::ModConfig;
    category.owner_mod_id = std::move(mod_id);
    std::lock_guard lock(mutex_);
    for (auto& c : mod_categories_) {
        if (c.owner_mod_id == category.owner_mod_id && c.id == category.id) {
            c.label = std::move(category.label);
            c.order = category.order;
            return true;
        }
    }
    mod_categories_.push_back(std::move(category));
    std::stable_sort(mod_categories_.begin(), mod_categories_.end(),
                     [](const SettingCategorySpec& a, const SettingCategorySpec& b) {
                         if (a.owner_mod_id != b.owner_mod_id) return a.owner_mod_id < b.owner_mod_id;
                         return a.order < b.order;
                     });
    return true;
}

bool SettingsRegistry::register_mod_item(SettingItemSpec spec) {
    if (spec.owner_mod_id.empty() || spec.id.empty() || spec.title.empty()) return false;
    if (spec.category.empty()) spec.category = "general";
    spec.target = SettingTarget::ModConfig;
    if (spec.type == SettingControlType::Toggle && spec.options.empty()) {
        spec.options = {"Off", "On"};
    }
    if (!std::isfinite(spec.min_value)) spec.min_value = 0.0f;
    if (!std::isfinite(spec.max_value)) spec.max_value = 1.0f;
    if (spec.min_value > spec.max_value) {
        std::swap(spec.min_value, spec.max_value);
    }
    if (!std::isfinite(spec.default_float)) {
        spec.default_float = spec.min_value;
    }

    std::lock_guard lock(mutex_);
    bool cat_exists = false;
    for (const auto& c : mod_categories_) {
        if (c.owner_mod_id == spec.owner_mod_id && c.id == spec.category) {
            cat_exists = true;
            break;
        }
    }
    if (!cat_exists) {
        const std::string label = (spec.category == "general") ? std::string("常规") : spec.category;
        mod_categories_.push_back(
            SettingCategorySpec{spec.category, label, 100, SettingTarget::ModConfig, spec.owner_mod_id});
        std::stable_sort(mod_categories_.begin(), mod_categories_.end(),
                         [](const SettingCategorySpec& a, const SettingCategorySpec& b) {
                             if (a.owner_mod_id != b.owner_mod_id) return a.owner_mod_id < b.owner_mod_id;
                             return a.order < b.order;
                         });
    }

    const int32_t max_idx = std::max<int32_t>(0, static_cast<int32_t>(spec.options.size()) - 1);
    const std::string pkey = mod_persist_key(spec.owner_mod_id, spec.id);
    StoredItem item;
    item.cur_option = std::clamp(spec.default_option, 0, max_idx);
    item.cur_float = std::clamp(spec.default_float, spec.min_value, spec.max_value);
    item.cur_text = spec.default_text;
    if (spec.type == SettingControlType::Toggle) {
        if (auto pit = persisted_mod_options_.find(pkey); pit != persisted_mod_options_.end()) {
            item.cur_option = std::clamp(pit->second, 0, max_idx);
        }
    } else if (spec.type == SettingControlType::Slider) {
        if (auto pit = persisted_mod_floats_.find(pkey);
            pit != persisted_mod_floats_.end() && std::isfinite(pit->second)) {
            item.cur_float = std::clamp(pit->second, spec.min_value, spec.max_value);
        }
    } else if (spec.type == SettingControlType::TextInput) {
        if (auto pit = persisted_mod_texts_.find(pkey); pit != persisted_mod_texts_.end()) {
            item.cur_text = pit->second;
        }
    }
    item.spec = std::move(spec);

    for (auto& existing : mod_items_) {
        if (existing.spec.owner_mod_id == item.spec.owner_mod_id && existing.spec.id == item.spec.id) {
            item.cur_option = std::clamp(existing.cur_option, 0, max_idx);
            item.cur_float = std::clamp(existing.cur_float, item.spec.min_value, item.spec.max_value);
            if (item.spec.type == SettingControlType::TextInput) {
                item.cur_text = existing.cur_text;
            }
            existing = std::move(item);
            return true;
        }
    }
    mod_items_.push_back(std::move(item));
    return true;
}

bool SettingsRegistry::update_mod_item(SettingItemSpec spec) {
    if (spec.owner_mod_id.empty() || spec.id.empty()) return false;
    std::lock_guard lock(mutex_);
    auto it = std::find_if(mod_items_.begin(), mod_items_.end(),
                           [&](const StoredItem& s) {
                               return s.spec.owner_mod_id == spec.owner_mod_id && s.spec.id == spec.id;
                           });
    if (it == mod_items_.end()) return false;
    if (!spec.title.empty()) it->spec.title = std::move(spec.title);
    if (!spec.description.empty() || spec.type == SettingControlType::TextDisplay) {
        it->spec.description = std::move(spec.description);
    }
    if (!spec.category.empty()) it->spec.category = std::move(spec.category);
    if (!spec.options.empty()) {
        it->spec.options = std::move(spec.options);
        const int32_t max_idx = std::max<int32_t>(0, static_cast<int32_t>(it->spec.options.size()) - 1);
        it->cur_option = std::clamp(it->cur_option, 0, max_idx);
    }
    if (!spec.default_text.empty() || it->spec.type == SettingControlType::TextDisplay) {
        it->spec.default_text = spec.default_text;
        it->cur_text = std::move(spec.default_text);
    }
    if (!spec.hint.empty()) it->spec.hint = std::move(spec.hint);
    if (!spec.submenu_id.empty()) it->spec.submenu_id = std::move(spec.submenu_id);
    if (!spec.target_submenu_id.empty()) it->spec.target_submenu_id = std::move(spec.target_submenu_id);
    if (spec.on_option_changed) it->spec.on_option_changed = std::move(spec.on_option_changed);
    if (spec.on_float_changed) it->spec.on_float_changed = std::move(spec.on_float_changed);
    if (spec.on_action) it->spec.on_action = std::move(spec.on_action);
    if (spec.on_text_changed) it->spec.on_text_changed = std::move(spec.on_text_changed);
    return true;
}

bool SettingsRegistry::remove_mod_item(std::string_view mod_id, std::string_view item_id) {
    if (mod_id.empty() || item_id.empty()) return false;
    std::lock_guard lock(mutex_);
    const size_t before = mod_items_.size();
    mod_items_.erase(
        std::remove_if(mod_items_.begin(), mod_items_.end(),
                       [&](const StoredItem& s) {
                           return s.spec.owner_mod_id == mod_id && s.spec.id == item_id;
                       }),
        mod_items_.end());
    return mod_items_.size() != before;
}

size_t SettingsRegistry::clear_mod_items(std::string_view mod_id,
                                         std::string_view category,
                                         std::string_view submenu_id) {
    if (mod_id.empty()) return 0;
    std::lock_guard lock(mutex_);
    const size_t before = mod_items_.size();
    mod_items_.erase(
        std::remove_if(mod_items_.begin(), mod_items_.end(),
                       [&](const StoredItem& s) {
                           if (s.spec.owner_mod_id != mod_id) return false;
                           if (!category.empty() && s.spec.category != category) return false;
                           if (!submenu_id.empty() && s.spec.submenu_id != submenu_id) return false;
                           return true;
                       }),
        mod_items_.end());
    return before - mod_items_.size();
}

bool SettingsRegistry::has_mod_config(std::string_view mod_id) const {
    if (mod_id.empty()) return false;
    std::lock_guard lock(mutex_);
    return std::any_of(mod_items_.begin(), mod_items_.end(),
                       [&](const StoredItem& s) { return s.spec.owner_mod_id == mod_id; });
}

std::vector<SettingCategorySpec> SettingsRegistry::mod_categories(std::string_view mod_id) const {
    std::lock_guard lock(mutex_);
    std::vector<SettingCategorySpec> out;
    for (const auto& c : mod_categories_) {
        if (c.owner_mod_id == mod_id) {
            out.push_back(c);
        }
    }
    return out;
}

std::vector<SettingItemSnapshot> SettingsRegistry::mod_item_snapshots(
    std::string_view mod_id, std::string_view category_filter) const {
    std::lock_guard lock(mutex_);
    std::vector<SettingItemSnapshot> out;
    for (const auto& it : mod_items_) {
        if (it.spec.owner_mod_id == mod_id &&
            (category_filter.empty() || it.spec.category == category_filter)) {
            out.push_back(SettingItemSnapshot{it.spec, it.cur_option, it.cur_float, it.cur_text});
        }
    }
    return out;
}

std::vector<SettingItemSnapshot> SettingsRegistry::mod_item_snapshots_in_submenu(
    std::string_view mod_id, std::string_view category_filter, std::string_view submenu_id) const {
    std::lock_guard lock(mutex_);
    std::vector<SettingItemSnapshot> out;
    for (const auto& it : mod_items_) {
        if (it.spec.owner_mod_id == mod_id &&
            it.spec.submenu_id == submenu_id &&
            (category_filter.empty() || it.spec.category == category_filter)) {
            out.push_back(SettingItemSnapshot{it.spec, it.cur_option, it.cur_float, it.cur_text});
        }
    }
    return out;
}

uint64_t SettingsRegistry::add_mod_change_listener(std::string mod_id,
                                                   std::string item_id,
                                                   SettingChangeListener listener) {
    if (mod_id.empty() || !listener) return 0;
    std::lock_guard lock(mutex_);
    const uint64_t id = next_change_sub_id_++;
    mod_change_subs_.push_back(ChangeSub{id, std::move(mod_id), std::move(item_id), std::move(listener)});
    return id;
}

bool SettingsRegistry::set_mod_option(std::string_view mod_id, std::string_view item_id, int32_t option_index) {
    std::function<void(int32_t)> cb;
    std::vector<SettingChangeListener> listeners;
    std::string persist_path;
    int32_t clamped = 0;
    float cur_f = 0.0f;
    {
        std::lock_guard lock(mutex_);
        auto it = std::find_if(mod_items_.begin(), mod_items_.end(),
                               [&](const StoredItem& s) {
                                   return s.spec.owner_mod_id == mod_id && s.spec.id == item_id;
                               });
        if (it == mod_items_.end() || it->spec.type != SettingControlType::Toggle) return false;
        const int32_t max_idx = static_cast<int32_t>(it->spec.options.size()) - 1;
        clamped = std::clamp(option_index, 0, std::max(0, max_idx));
        it->cur_option = clamped;
        persisted_mod_options_[mod_persist_key(it->spec.owner_mod_id, it->spec.id)] = clamped;
        cur_f = it->cur_float;
        cb = it->spec.on_option_changed;
        persist_path = persistence_path_;
        for (const auto& sub : mod_change_subs_) {
            if (sub.cb && sub.owner_mod_id == mod_id && (sub.item_id.empty() || sub.item_id == item_id)) {
                listeners.push_back(sub.cb);
            }
        }
    }
    if (!persist_path.empty()) {
        save_to_file(persist_path);
    }
    if (cb) cb(clamped);
    for (const auto& l : listeners) l(item_id, clamped, cur_f);
    return true;
}

std::optional<int32_t> SettingsRegistry::get_mod_option(std::string_view mod_id, std::string_view item_id) const {
    std::lock_guard lock(mutex_);
    auto it = std::find_if(mod_items_.begin(), mod_items_.end(),
                           [&](const StoredItem& s) {
                               return s.spec.owner_mod_id == mod_id && s.spec.id == item_id;
                           });
    if (it == mod_items_.end() || it->spec.type != SettingControlType::Toggle) return std::nullopt;
    return it->cur_option;
}

bool SettingsRegistry::set_mod_float(std::string_view mod_id, std::string_view item_id, float value) {
    if (!std::isfinite(value)) return false;
    std::function<void(float)> cb;
    std::vector<SettingChangeListener> listeners;
    std::string persist_path;
    float clamped = value;
    int32_t cur_opt = 0;
    {
        std::lock_guard lock(mutex_);
        auto it = std::find_if(mod_items_.begin(), mod_items_.end(),
                               [&](const StoredItem& s) {
                                   return s.spec.owner_mod_id == mod_id && s.spec.id == item_id;
                               });
        if (it == mod_items_.end() || it->spec.type != SettingControlType::Slider) return false;
        clamped = std::clamp(value, it->spec.min_value, it->spec.max_value);
        it->cur_float = clamped;
        persisted_mod_floats_[mod_persist_key(it->spec.owner_mod_id, it->spec.id)] = clamped;
        cur_opt = it->cur_option;
        cb = it->spec.on_float_changed;
        persist_path = persistence_path_;
        for (const auto& sub : mod_change_subs_) {
            if (sub.cb && sub.owner_mod_id == mod_id && (sub.item_id.empty() || sub.item_id == item_id)) {
                listeners.push_back(sub.cb);
            }
        }
    }
    if (!persist_path.empty()) {
        save_to_file(persist_path);
    }
    if (cb) cb(clamped);
    for (const auto& l : listeners) l(item_id, cur_opt, clamped);
    return true;
}

std::optional<float> SettingsRegistry::get_mod_float(std::string_view mod_id, std::string_view item_id) const {
    std::lock_guard lock(mutex_);
    auto it = std::find_if(mod_items_.begin(), mod_items_.end(),
                           [&](const StoredItem& s) {
                               return s.spec.owner_mod_id == mod_id && s.spec.id == item_id;
                           });
    if (it == mod_items_.end() || it->spec.type != SettingControlType::Slider) return std::nullopt;
    return it->cur_float;
}

bool SettingsRegistry::set_mod_text(std::string_view mod_id, std::string_view item_id, std::string_view value) {
    std::function<void(const std::string&)> cb;
    std::vector<SettingChangeListener> listeners;
    std::string persist_path;
    std::string val_copy(value);
    int32_t cur_opt = 0;
    float cur_f = 0.0f;
    {
        std::lock_guard lock(mutex_);
        auto it = std::find_if(mod_items_.begin(), mod_items_.end(),
                               [&](const StoredItem& s) {
                                   return s.spec.owner_mod_id == mod_id && s.spec.id == item_id;
                               });
        if (it == mod_items_.end() ||
            (it->spec.type != SettingControlType::TextInput && it->spec.type != SettingControlType::TextDisplay)) {
            return false;
        }
        it->cur_text = val_copy;
        if (it->spec.type == SettingControlType::TextInput) {
            persisted_mod_texts_[mod_persist_key(it->spec.owner_mod_id, it->spec.id)] = val_copy;
            persist_path = persistence_path_;
        }
        cur_opt = it->cur_option;
        cur_f = it->cur_float;
        cb = it->spec.on_text_changed;
        for (const auto& sub : mod_change_subs_) {
            if (sub.cb && sub.owner_mod_id == mod_id && (sub.item_id.empty() || sub.item_id == item_id)) {
                listeners.push_back(sub.cb);
            }
        }
    }
    if (!persist_path.empty()) {
        save_to_file(persist_path);
    }
    if (cb) cb(val_copy);
    for (const auto& l : listeners) l(item_id, cur_opt, cur_f);
    return true;
}

std::optional<std::string> SettingsRegistry::get_mod_text(std::string_view mod_id, std::string_view item_id) const {
    std::lock_guard lock(mutex_);
    auto it = std::find_if(mod_items_.begin(), mod_items_.end(),
                           [&](const StoredItem& s) {
                               return s.spec.owner_mod_id == mod_id && s.spec.id == item_id;
                           });
    if (it == mod_items_.end() ||
        (it->spec.type != SettingControlType::TextInput && it->spec.type != SettingControlType::TextDisplay)) {
        return std::nullopt;
    }
    return it->cur_text;
}

bool SettingsRegistry::trigger_mod_action(std::string_view mod_id, std::string_view item_id) {
    std::function<void()> cb;
    {
        std::lock_guard lock(mutex_);
        auto it = std::find_if(mod_items_.begin(), mod_items_.end(),
                               [&](const StoredItem& s) {
                                   return s.spec.owner_mod_id == mod_id && s.spec.id == item_id;
                               });
        if (it == mod_items_.end() ||
            (it->spec.type != SettingControlType::ActionButton &&
             it->spec.type != SettingControlType::TextInput &&
             it->spec.type != SettingControlType::Submenu)) {
            return false;
        }
        cb = it->spec.on_action;
    }
    if (cb) cb();
    return true;
}

size_t SettingsRegistry::mod_item_count(std::string_view mod_id) const {
    std::lock_guard lock(mutex_);
    size_t n = 0;
    for (const auto& it : mod_items_) {
        if (it.spec.owner_mod_id == mod_id) ++n;
    }
    return n;
}

bool SettingsRegistry::save_to_file(std::string_view path) const {
    if (path.empty()) return false;
    core::json::JsonObject root;
    {
        std::lock_guard lock(mutex_);
        std::unordered_map<std::string, int32_t> merged_opts = persisted_options_;
        std::unordered_map<std::string, float> merged_floats = persisted_floats_;
        std::unordered_map<std::string, std::string> merged_texts = persisted_texts_;
        for (const auto& item : items_) {
            if (item.spec.type == SettingControlType::Toggle) {
                merged_opts[item.spec.id] = item.cur_option;
            } else if (item.spec.type == SettingControlType::Slider) {
                merged_floats[item.spec.id] = item.cur_float;
            } else if (item.spec.type == SettingControlType::TextInput) {
                merged_texts[item.spec.id] = item.cur_text;
            }
        }

        std::unordered_map<std::string, int32_t> merged_mod_opts = persisted_mod_options_;
        std::unordered_map<std::string, float> merged_mod_floats = persisted_mod_floats_;
        std::unordered_map<std::string, std::string> merged_mod_texts = persisted_mod_texts_;
        for (const auto& item : mod_items_) {
            const std::string pkey = mod_persist_key(item.spec.owner_mod_id, item.spec.id);
            if (item.spec.type == SettingControlType::Toggle) {
                merged_mod_opts[pkey] = item.cur_option;
            } else if (item.spec.type == SettingControlType::Slider) {
                merged_mod_floats[pkey] = item.cur_float;
            } else if (item.spec.type == SettingControlType::TextInput) {
                merged_mod_texts[pkey] = item.cur_text;
            }
        }

        auto pack_ints = [](const std::unordered_map<std::string, int32_t>& m) {
            std::vector<std::pair<std::string, int32_t>> sorted(m.begin(), m.end());
            std::sort(sorted.begin(), sorted.end(),
                      [](const auto& a, const auto& b) { return a.first < b.first; });
            core::json::JsonObject obj;
            obj.reserve(sorted.size());
            for (const auto& [k, v] : sorted) {
                obj.emplace_back(k, core::json::JsonVal{static_cast<double>(v)});
            }
            return core::json::JsonVal{std::move(obj)};
        };
        auto pack_floats = [](const std::unordered_map<std::string, float>& m) {
            std::vector<std::pair<std::string, float>> sorted(m.begin(), m.end());
            std::sort(sorted.begin(), sorted.end(),
                      [](const auto& a, const auto& b) { return a.first < b.first; });
            core::json::JsonObject obj;
            obj.reserve(sorted.size());
            for (const auto& [k, v] : sorted) {
                if (std::isfinite(v)) {
                    obj.emplace_back(k, core::json::JsonVal{static_cast<double>(v)});
                }
            }
            return core::json::JsonVal{std::move(obj)};
        };
        auto pack_strings = [](const std::unordered_map<std::string, std::string>& m) {
            std::vector<std::pair<std::string, std::string>> sorted(m.begin(), m.end());
            std::sort(sorted.begin(), sorted.end(),
                      [](const auto& a, const auto& b) { return a.first < b.first; });
            core::json::JsonObject obj;
            obj.reserve(sorted.size());
            for (const auto& [k, v] : sorted) {
                obj.emplace_back(k, core::json::JsonVal{v});
            }
            return core::json::JsonVal{std::move(obj)};
        };

        root.emplace_back("options", pack_ints(merged_opts));
        root.emplace_back("floats", pack_floats(merged_floats));
        root.emplace_back("texts", pack_strings(merged_texts));
        root.emplace_back("mod_options", pack_ints(merged_mod_opts));
        root.emplace_back("mod_floats", pack_floats(merged_mod_floats));
        root.emplace_back("mod_texts", pack_strings(merged_mod_texts));
    }

    return data::save_versioned_document(
        std::filesystem::path(path), "settings", /*schema_version=*/1,
        core::json::JsonVal{std::move(root)});
}

bool SettingsRegistry::load_from_file(std::string_view path) {
    if (path.empty()) return false;
    const auto doc = data::load_versioned_document(
        std::filesystem::path(path), "settings", /*current_schema_version=*/1);
    if (doc.ok() && doc.payload.is_obj()) {
        std::lock_guard lock(mutex_);
        auto apply_opt = [&](const std::string& key, int32_t parsed_i) {
            persisted_options_[key] = parsed_i;
            for (auto& item : items_) {
                if (item.spec.id == key && item.spec.type == SettingControlType::Toggle) {
                    const int32_t max_idx = static_cast<int32_t>(item.spec.options.size()) - 1;
                    item.cur_option = std::clamp(parsed_i, 0, std::max(0, max_idx));
                    break;
                }
            }
        };
        auto apply_flt = [&](const std::string& key, float parsed_f) {
            if (!std::isfinite(parsed_f)) return;
            persisted_floats_[key] = parsed_f;
            for (auto& item : items_) {
                if (item.spec.id == key && item.spec.type == SettingControlType::Slider) {
                    item.cur_float = std::clamp(parsed_f, item.spec.min_value, item.spec.max_value);
                    break;
                }
            }
        };
        auto apply_mopt = [&](const std::string& pkey, int32_t parsed_i) {
            persisted_mod_options_[pkey] = parsed_i;
            for (auto& item : mod_items_) {
                if (mod_persist_key(item.spec.owner_mod_id, item.spec.id) == pkey &&
                    item.spec.type == SettingControlType::Toggle) {
                    const int32_t max_idx = static_cast<int32_t>(item.spec.options.size()) - 1;
                    item.cur_option = std::clamp(parsed_i, 0, std::max(0, max_idx));
                    break;
                }
            }
        };
        auto apply_mflt = [&](const std::string& pkey, float parsed_f) {
            if (!std::isfinite(parsed_f)) return;
            persisted_mod_floats_[pkey] = parsed_f;
            for (auto& item : mod_items_) {
                if (mod_persist_key(item.spec.owner_mod_id, item.spec.id) == pkey &&
                    item.spec.type == SettingControlType::Slider) {
                    item.cur_float = std::clamp(parsed_f, item.spec.min_value, item.spec.max_value);
                    break;
                }
            }
        };

        if (const auto* o = doc.payload.find("options"); o && o->is_obj()) {
            for (const auto& [k, v] : *o->as_obj()) {
                if (v.is_num()) apply_opt(k, static_cast<int32_t>(v.as_int()));
            }
        }
        if (const auto* f = doc.payload.find("floats"); f && f->is_obj()) {
            for (const auto& [k, v] : *f->as_obj()) {
                if (v.is_num()) apply_flt(k, static_cast<float>(v.as_num()));
            }
        }
        if (const auto* mo = doc.payload.find("mod_options"); mo && mo->is_obj()) {
            for (const auto& [k, v] : *mo->as_obj()) {
                if (v.is_num()) apply_mopt(k, static_cast<int32_t>(v.as_int()));
            }
        }
        if (const auto* mf = doc.payload.find("mod_floats"); mf && mf->is_obj()) {
            for (const auto& [k, v] : *mf->as_obj()) {
                if (v.is_num()) apply_mflt(k, static_cast<float>(v.as_num()));
            }
        }
        if (const auto* t = doc.payload.find("texts"); t && t->is_obj()) {
            for (const auto& [k, v] : *t->as_obj()) {
                if (v.is_str()) {
                    persisted_texts_[k] = v.as_str();
                    for (auto& item : items_) {
                        if (item.spec.id == k && item.spec.type == SettingControlType::TextInput) {
                            item.cur_text = v.as_str();
                            break;
                        }
                    }
                }
            }
        }
        if (const auto* mt = doc.payload.find("mod_texts"); mt && mt->is_obj()) {
            for (const auto& [k, v] : *mt->as_obj()) {
                if (v.is_str()) {
                    persisted_mod_texts_[k] = v.as_str();
                    for (auto& item : mod_items_) {
                        if (mod_persist_key(item.spec.owner_mod_id, item.spec.id) == k &&
                            item.spec.type == SettingControlType::TextInput) {
                            item.cur_text = v.as_str();
                            break;
                        }
                    }
                }
            }
        }
        return true;
    }
    if (doc.status != data::DocumentLoadStatus::LegacyFormat) return false;

    // Seamless read fallback for pre- legacy `I:/F:/MI:/MF:` line format
    std::ifstream ifs(std::string(path), std::ios::binary);
    if (!ifs) return false;
    std::lock_guard lock(mutex_);
    std::string line;
    while (std::getline(ifs, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.size() >= 5 && line[0] == 'M' && (line[1] == 'I' || line[1] == 'F') && line[2] == ':') {
            const size_t eq = line.find('=', 3);
            if (eq == std::string::npos) continue;
            const std::string pkey = line.substr(3, eq - 3);
            const std::string val = line.substr(eq + 1);
            if (line[1] == 'I') {
                const int32_t parsed_i = static_cast<int32_t>(std::atoi(val.c_str()));
                persisted_mod_options_[pkey] = parsed_i;
                for (auto& item : mod_items_) {
                    if (mod_persist_key(item.spec.owner_mod_id, item.spec.id) == pkey &&
                        item.spec.type == SettingControlType::Toggle) {
                        const int32_t max_idx = static_cast<int32_t>(item.spec.options.size()) - 1;
                        item.cur_option = std::clamp(parsed_i, 0, std::max(0, max_idx));
                        break;
                    }
                }
            } else {
                const float parsed_f = static_cast<float>(std::atof(val.c_str()));
                if (std::isfinite(parsed_f)) {
                    persisted_mod_floats_[pkey] = parsed_f;
                    for (auto& item : mod_items_) {
                        if (mod_persist_key(item.spec.owner_mod_id, item.spec.id) == pkey &&
                            item.spec.type == SettingControlType::Slider) {
                            item.cur_float = std::clamp(parsed_f, item.spec.min_value, item.spec.max_value);
                            break;
                        }
                    }
                }
            }
            continue;
        }
        if (line.size() < 4 || line[1] != ':') continue;
        const size_t eq = line.find('=', 2);
        if (eq == std::string::npos) continue;
        const char kind = line[0];
        const std::string key = line.substr(2, eq - 2);
        const std::string val = line.substr(eq + 1);

        if (kind == 'I') {
            const int32_t parsed_i = static_cast<int32_t>(std::atoi(val.c_str()));
            persisted_options_[key] = parsed_i;
            for (auto& item : items_) {
                if (item.spec.id == key && item.spec.type == SettingControlType::Toggle) {
                    const int32_t max_idx = static_cast<int32_t>(item.spec.options.size()) - 1;
                    item.cur_option = std::clamp(parsed_i, 0, std::max(0, max_idx));
                    break;
                }
            }
        } else if (kind == 'F') {
            const float parsed_f = static_cast<float>(std::atof(val.c_str()));
            if (std::isfinite(parsed_f)) {
                persisted_floats_[key] = parsed_f;
                for (auto& item : items_) {
                    if (item.spec.id == key && item.spec.type == SettingControlType::Slider) {
                        item.cur_float = std::clamp(parsed_f, item.spec.min_value, item.spec.max_value);
                        break;
                    }
                }
            }
        }
    }
    return true;
}

size_t SettingsRegistry::item_count() const {
    std::lock_guard lock(mutex_);
    return items_.size();
}

SettingsSignatureStatus SettingsRegistry::verify_host_signatures(const core::IBinaryImage& image) const {
    core::SignatureResolver sig(image);
    SettingsSignatureStatus st{};
    st.tab_content_create_ok = sig.verify_entry(bindings::CocosFactorySignatures::kSettingsTabContent).has_value();
    st.create_row_ok         = sig.verify_entry(bindings::CocosFactorySignatures::kSettingsRowFactory).has_value();
    return st;
}

bool SettingsRegistry::install_inline_hooks(const core::IBinaryImage& /*image*/,
                                            core::NativeHookRegistry& registry,
                                            core::ILogger* logger) {
    if (inline_installed_) return true;
    if (!registry.is_inline_hooking_available()) {
        return false;
    }

    auto& st = settings_hook_state();
    st.instance.store(this, std::memory_order_release);

    ArkHookResult res{};
    if (!registry.hook_inline_verified("ark:settings_registry",
                                       bindings::CocosFactorySignatures::kSettingsTabContent,
                                       reinterpret_cast<void*>(&hooked_settings_tab_create),
                                       100, &res)) {
        st.instance.store(nullptr, std::memory_order_release);
        if (logger) {
            logger->log(ARK_LOG_WARN, "SettingsRegistry",
                        "Signature mismatch or hook error on SettingsLayerTabContent::create; chained hook skipped");
        }
        return false;
    }

    st.next_tab_create.store(res.next_fn_slot, std::memory_order_release);
    registry_ = &registry;
    registry_hook_handle_ = res.handle;
    inline_installed_ = true;
    if (logger) {
        logger->log(ARK_LOG_INFO, "SettingsRegistry",
                    "Installed chained SettingsLayerTabContent::create hook");
    }
    return true;
}

void SettingsRegistry::uninstall_inline_hooks() {
    if (!inline_installed_) return;
    if (registry_ && registry_hook_handle_ != 0) {
        registry_->unhook(registry_hook_handle_, "ark:settings_registry");
    }
    registry_hook_handle_ = 0;
    registry_ = nullptr;
    inline_installed_ = false;
    auto& st = settings_hook_state();
    st.next_tab_create.store(nullptr, std::memory_order_release);
    st.instance.store(nullptr, std::memory_order_release);
}

void SettingsRegistry::set_tab_created_listener(SettingsTabCreatedListener listener) {
    std::lock_guard lock(mutex_);
    tab_listener_ = std::move(listener);
}

void SettingsRegistry::notify_tab_created(void* tab_content_node, int32_t tab_index) {
    SettingsTabCreatedListener cb;
    {
        std::lock_guard lock(mutex_);
        cb = tab_listener_;
    }
    if (cb) {
        cb(tab_content_node, tab_index);
    }
}

} // namespace ark::runtime
