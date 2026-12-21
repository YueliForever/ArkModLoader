#include "host/capability_graph.hpp"

#include <map>
#include <utility>

namespace ark::runtime {
namespace {

void add_unique(std::vector<std::string>& names, const std::string& name) {
    if (!name.empty() && std::ranges::find(names, name) == names.end()) names.push_back(name);
}

// Keep per-provider diagnostics even when another provider satisfies the name.
void summarize(ModuleCapabilityStatus& node) {
    node.active_capabilities.clear();
    node.degraded_capabilities.clear();
    node.declared_capabilities.clear();
    for (auto& status : node.capability_statuses) {
        status.owner_module_id = node.module_id;
        status.active = status.active && status.supported && node.is_active();
        node.declared_capabilities.push_back(status.capability);
        (status.active ? node.active_capabilities : node.degraded_capabilities).push_back(status.capability);
    }
}

void prepare_external(ModuleCapabilityStatus& node) {
    for (const auto& name : node.active_capabilities) add_unique(node.declared_capabilities, name);
    for (const auto& name : node.declared_capabilities) {
        if (name.empty() || std::ranges::find(node.capability_statuses, name, &CapabilityStatus::capability)
                            != node.capability_statuses.end()) continue;
        auto& status = node.capability_statuses.emplace_back();
        status.capability = name;
        status.supported = node.state != ModuleActivationState::DegradedMissingBindings;
        status.active = node.is_active() && std::ranges::find(node.active_capabilities, name) != node.active_capabilities.end();
        status.required_bindings_total = node.required_bindings_total;
        status.required_bindings_satisfied = node.required_bindings_satisfied;
        status.missing_bindings = node.missing_bindings;
        if (!status.active) status.reason = node.reason.empty() ? "Extension unavailable" : node.reason;
    }
    summarize(node);
}

} // namespace

void CapabilitySnapshot::submit_modules(CapabilityGraph graph) {
    graph.active_capabilities.clear();
    graph.degraded_capabilities.clear();
    graph.degraded_modules.clear();
    graph.capability_statuses.clear();
    graph.version = graph.scene_generation = 0;
    graph.scene_active = false;
    for (auto& node : graph.modules) summarize(node);
    std::unique_lock lock(writer_mutex_);
    if (stopped_ || (modules_ == graph && load())) return;
    modules_ = std::move(graph);
    publish_locked(lock);
}

void CapabilitySnapshot::set_readiness(std::string_view owner, std::string_view capability, bool ready) {
    std::unique_lock lock(writer_mutex_);
    if (stopped_) return;
    const auto node = std::ranges::find(modules_.modules, owner, &ModuleCapabilityStatus::module_id);
    if (node == modules_.modules.end() || !node->is_active()) return;
    auto& rows = node->capability_statuses;
    const auto row = std::ranges::find(rows, capability, &CapabilityStatus::capability);
    if (row == rows.end() || !row->supported || row->active == ready) return;
    row->active = ready;
    row->reason = ready ? "" : "Capability unavailable at runtime";
    summarize(*node);
    publish_locked(lock);
}

void CapabilitySnapshot::submit_host(std::vector<CapabilityStatus> facts, Policy policy) {
    std::unique_lock lock(writer_mutex_);
    if (stopped_) return;
    host_ = std::move(facts);
    policy_ = std::move(policy);
    publish_locked(lock);
}

uint64_t CapabilitySnapshot::submit_external(ModuleCapabilityStatus node) {
    if (node.module_id.empty()) return 0;
    if (node.user_mod) node.first_party_instance_id = 0;
    prepare_external(node);
    std::unique_lock lock(writer_mutex_);
    if (stopped_ || modules_.find_module(node.module_id)) return 0;
    const auto token = ++next_registration_;
    const auto it = std::ranges::find_if(external_, [&](const External& e) { return e.node.module_id == node.module_id; });
    if (it == external_.end()) {
        external_.push_back({token, std::move(node)});
    } else {
        if (it->node.user_mod != node.user_mod) return 0;
        it->registration = token;
        if (it->node == node) return token;
        it->node = std::move(node);
    }
    publish_locked(lock);
    return token;
}

bool CapabilitySnapshot::withdraw(std::string_view id, uint64_t registration) {
    std::unique_lock lock(writer_mutex_);
    if (stopped_ || !registration || !std::erase_if(external_, [&](const External& e) {
            return e.registration == registration && e.node.module_id == id;
        })) return false;
    publish_locked(lock);
    return true;
}

void CapabilitySnapshot::publish_locked(std::unique_lock<std::mutex>& lock) {
    const auto change = ++change_;
    auto graph = modules_;
    std::map<std::string, CapabilityStatus, std::less<>> merged;
    auto merge = [&](const CapabilityStatus& value) {
        if (value.capability.empty()) return;
        auto [it, inserted] = merged.try_emplace(value.capability, value);
        if (!inserted && !it->second.active && (value.active || (!it->second.supported && value.supported))) {
            it->second = value;
        }
    };
    for (const auto& status : host_) merge(status);
    for (const auto& node : graph.modules) {
        for (const auto& status : node.capability_statuses) merge(status);
    }
    // An extension tag cannot supply a missing kernel service or platform feature.
    for (const auto& ext : external_) {
        graph.modules.push_back(ext.node);
        for (const auto& status : ext.node.capability_statuses) {
            const auto it = merged.find(status.capability);
            if (it != merged.end() && (modules_.find_module(it->second.owner_module_id) ||
                                       it->second.owner_module_id == "host")) continue;
            merge(status);
        }
    }
    for (const auto& node : graph.modules) {
        if (is_activation_state_degraded(node.state)) graph.degraded_modules.push_back(node.module_id);
    }
    for (auto& [name, value] : merged) {
        (value.active ? graph.active_capabilities : graph.degraded_capabilities).push_back(name);
        graph.capability_statuses.emplace_back(std::move(value));
    }

    // The policy consumes values, never module objects. Reentrant or competing
    // submissions supersede this candidate, so an older build cannot win.
    if (policy_) {
        auto policy = policy_;
        lock.unlock();
        auto derived = policy(graph);
        lock.lock();
        if (stopped_ || change != change_) return;
        auto& name = derived.capability;
        std::erase(graph.active_capabilities, name);
        std::erase(graph.degraded_capabilities, name);
        std::erase_if(graph.capability_statuses, [&](const auto& cs) { return cs.capability == name; });
        auto& list = derived.active ? graph.active_capabilities : graph.degraded_capabilities;
        list.insert(std::ranges::lower_bound(list, name), name);
        const auto pos = std::ranges::lower_bound(graph.capability_statuses, name, {}, &CapabilityStatus::capability);
        graph.capability_statuses.insert(pos, std::move(derived));
    }
    replace_locked(std::move(graph));
}

void CapabilitySnapshot::replace_locked(CapabilityGraph graph) const {
    const auto previous = load();
    graph.version = previous ? previous->version + 1 : 1;
    graph.scene_generation = scene_generation_;
    graph.scene_active = scene_active_;
    auto next = std::make_shared<const CapabilityGraph>(std::move(graph));
    std::lock_guard lock(read_mutex_);
    graph_ = std::move(next);
}

void CapabilitySnapshot::scene_changed(uint64_t generation, bool active) const {
    std::lock_guard lock(writer_mutex_);
    if (stopped_ || generation < scene_generation_ ||
        (scene_generation_ == generation && scene_active_ == active)) return;
    scene_generation_ = generation;
    scene_active_ = active;
    // A scene edge never re-probes any binding, module or extension.
    if (const auto previous = load()) replace_locked(*previous);
}

void CapabilitySnapshot::stop() {
    std::lock_guard lock(writer_mutex_);
    if (stopped_) return;
    stopped_ = true;
    ++change_;
    scene_generation_ = 0;
    scene_active_ = false;
    replace_locked({});
    modules_ = {};
    external_.clear();
    host_.clear();
    policy_ = {};
}

CapabilitySnapshot::Registration::Registration(CapabilitySnapshot* source)
    : source_(source), thread_(std::this_thread::get_id()) {
    if (!source_) return;
    std::lock_guard lock(source_->writer_mutex_);
    source_->registrations_.push_back(this);
}

CapabilitySnapshot::Registration::~Registration() {
    if (!source_) return;
    std::lock_guard lock(source_->writer_mutex_);
    std::erase(source_->registrations_, this);
}

void CapabilitySnapshot::Registration::attach(ModuleCapabilityStatus& owner) {
    if (!source_) return;
    std::lock_guard lock(source_->writer_mutex_);
    if (owner.is_active()) {
        for (const auto& name : pending_) add_unique(owner.active_capabilities, name);
    }
    pending_.clear();
    std::erase(source_->registrations_, this);
    source_ = nullptr;
}

void CapabilitySnapshot::Registration::reset() {
    if (!source_) return;
    std::lock_guard lock(source_->writer_mutex_);
    pending_.clear();
}

bool CapabilitySnapshot::add_registered(const std::vector<std::string>& names) {
    std::unique_lock lock(writer_mutex_);
    if (stopped_) return false;
    for (auto it = registrations_.rbegin(); it != registrations_.rend(); ++it) {
        if ((*it)->thread_ != std::this_thread::get_id()) continue;
        for (const auto& name : names) add_unique((*it)->pending_, name);
        return true;
    }
    return false;
}

} // namespace ark::runtime
