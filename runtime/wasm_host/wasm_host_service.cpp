#include "wasm_host/wasm_host_service.hpp"

#include <algorithm>
#include <atomic>
#include <fstream>
#include <utility>

#include "ark/core/crash_breadcrumb.hpp"
#include "ark/core/fs_utf8.hpp"
#include "wasm_host/wasm_module.hpp"

namespace ark::runtime {
namespace {

constexpr uint32_t kPagesPerMiB = 16;
std::atomic<uint32_t> reserved_memory_mib{0};

bool reserve_memory(uint32_t amount) {
    uint32_t used = reserved_memory_mib.load();
    while (amount <= IWasmHostPort::kMaxMemoryMiB - used) {
        if (reserved_memory_mib.compare_exchange_weak(used, used + amount)) return true;
    }
    return false;
}

} // namespace

struct WasmHostService::Instance {
    Instance(std::vector<uint8_t> bytes, core::OwnerToken owner,
             const WasmImportBindings& bindings)
        : module(std::make_unique<WasmModule>(std::move(bytes))) {
        context.mod_id = owner->mod_id;
        context.owner = std::move(owner);
        context.bindings = &bindings;
    }

    ~Instance() {
        module.reset();
        reserved_memory_mib.fetch_sub(memory_mib);
    }

    std::unique_ptr<WasmModule> module;
    WasmImportContext context;
    std::mutex exec_mutex;
    uint32_t memory_mib = 0;
    std::atomic<bool> ready{false};
    std::atomic<bool> removed{false};
    std::atomic<bool> has_frame_callback{false};
};

WasmHostService::WasmHostService(uint32_t fuel, WasmImportBindings bindings)
    : bindings_(std::move(bindings)), fuel_(std::clamp(fuel, 1u, kMaxFuel)) {}

WasmHostService::~WasmHostService() {
    decltype(instances_) retired;
    {
        std::scoped_lock lock(mutex_);
        retired.swap(instances_);
    }
    for (const auto& [_, instance] : retired) instance->context.owner->revoke();
}

bool WasmHostService::load(std::string_view mod_id, const std::filesystem::path& root,
                           std::string_view entry, uint32_t memory_mib, uint32_t capabilities,
                           std::string& error) {
    namespace fs = std::filesystem;
    std::error_code ec;
    const auto base = fs::canonical(root, ec);
    if (ec) {
        error = "Cannot resolve WebAssembly mod directory";
        return false;
    }
    const auto file = fs::canonical(base / core::path_from_utf8(entry), ec);
    const auto relative = file.lexically_relative(base);
    if (ec || relative.empty() || *relative.begin() == ".." ||
        file.extension() != ".wasm" || !fs::is_regular_file(file, ec)) {
        error = "wasm_entry must resolve to a .wasm file inside the mod directory";
        return false;
    }

    std::ifstream input(file, std::ios::binary | std::ios::ate);
    const auto size = input.tellg();
    if (size <= 0 || size > static_cast<std::streamoff>(kMaxBinaryBytes)) {
        error = "WebAssembly file is empty, unreadable, or larger than 4 MiB";
        return false;
    }
    input.seekg(0);
    std::vector<uint8_t> bytes(static_cast<size_t>(size));
    if (!input.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(size))) {
        error = "Cannot read WebAssembly file";
        return false;
    }
    return load_bytes(mod_id, std::move(bytes), memory_mib, error, capabilities);
}

bool WasmHostService::load_bytes(std::string_view mod_id, std::vector<uint8_t> bytes,
                                 uint32_t memory_mib, std::string& error, uint32_t capabilities) {
    error.clear();
    if (mod_id.empty() || bytes.size() > kMaxBinaryBytes ||
        memory_mib == 0 || memory_mib > kMaxMemoryMiB) {
        error = "Invalid WebAssembly module id, size, or memory limit";
        return false;
    }

    auto owner = core::current_owner();
    if (!owner) {
        core::ModManifest manifest;
        manifest.id = mod_id;
        manifest.capabilities = capabilities;
        manifest.wasm_memory_limit_mib = memory_mib;
        owner = core::issue_owner(manifest, core::Backend::Wasm);
    }
    if (!owner || owner->backend != core::Backend::Wasm || owner->mod_id != mod_id ||
        !owner->active() || owner->capabilities.load() != capabilities || owner->memory_limit_mib != memory_mib) {
        error = "Invalid WebAssembly activation or budget";
        return false;
    }
    core::OwnerScope scope(owner);
    auto instance = std::make_shared<Instance>(std::move(bytes), owner, bindings_);
    std::scoped_lock exec(instance->exec_mutex);
    {
        std::scoped_lock lock(mutex_);
        if (instances_.contains(mod_id)) {
            error = "WebAssembly module already loaded";
            return false;
        }
        if (!reserve_memory(memory_mib)) {
            error = "Global WebAssembly linear memory budget exhausted";
            return false;
        }
        instance->memory_mib = memory_mib;
        instances_.emplace(std::string(mod_id), instance);
    }

    core::CrashBreadcrumb::Scope breadcrumb(mod_id, "wasm.init");
    instance->context.begin({});
    if (!instance->module->instantiate(memory_mib * kPagesPerMiB, instance->context, error) ||
        !instance->module->initialize(fuel_, error)) {
        unload(mod_id);
        return false;
    }
    if (instance->removed.load(std::memory_order_acquire) || !owner->active()) {
        unload(mod_id);
        error = "WebAssembly module was unloaded during initialization";
        return false;
    }
    instance->ready.store(true, std::memory_order_release);
    instance->has_frame_callback = instance->module->has_export("ark_frame");
    return true;
}

void WasmHostService::unload(std::string_view mod_id) {
    std::shared_ptr<Instance> retired;
    {
        std::scoped_lock lock(mutex_);
        const auto current = instances_.find(mod_id);
        if (current == instances_.end()) return;
        if (core::current_owner() && core::current_owner() != current->second->context.owner) return;
        retired = std::move(current->second);
        retired->removed.store(true, std::memory_order_release);
        instances_.erase(current);
    }
    retired->context.owner->revoke();
}

bool WasmHostService::call_i32(std::string_view mod_id, std::string_view name,
                               std::span<const uint32_t> args, uint32_t& result,
                               bool& trapped, std::string& error) {
    std::string output;
    return exchange(mod_id, name, {}, args, result, output, trapped, error);
}

bool WasmHostService::exchange(std::string_view mod_id, std::string_view name, std::string_view input,
                               std::span<const uint32_t> args, uint32_t& result, std::string& output,
                               bool& trapped, std::string& error) {
    error.clear();
    output.clear();
    trapped = false;
    if (input.size() > WasmImportContext::kMaxExchangeBytes || name.empty() || name.size() > 128 ||
        name.find('\0') != std::string_view::npos || name == "ark_init") {
        error = "Invalid WebAssembly export name or binary payload";
        return false;
    }
    std::shared_ptr<Instance> instance;
    {
        std::scoped_lock lock(mutex_);
        const auto found = instances_.find(mod_id);
        if (found != instances_.end()) instance = found->second;
    }
    // A Lua caller can only reach the Wasm child of this package activation.
    // The embedding host can also invoke an export directly.
    const auto& caller = core::current_owner();
    if (!instance || (caller && (!caller->active() || caller->backend != core::Backend::Lua ||
                                 caller->instance_id != instance->context.owner->instance_id))) {
        error = "WebAssembly module unavailable";
        return false;
    }
    return exchange_instance(*instance, name, input, args, result, output, trapped, error);
}

bool WasmHostService::exchange_instance(Instance& instance, std::string_view name, std::string_view input,
                                        std::span<const uint32_t> args, uint32_t& result, std::string& output,
                                        bool& trapped, std::string& error) {
    core::OwnerScope scope(instance.context.owner);
    if (!instance.context.owner->active() || !instance.ready.load(std::memory_order_acquire)) {
        error = "WebAssembly module unavailable";
        return false;
    }
    bool ok = false;
    {
        std::scoped_lock lock(instance.exec_mutex);
        if (!instance.context.owner->active() || instance.removed.load(std::memory_order_acquire)) {
            error = "WebAssembly module unavailable";
            return false;
        }
        auto& context = instance.context;
        context.begin(input);
        core::CrashBreadcrumb::Scope breadcrumb(context.mod_id, "wasm.callback");
        ok = instance.module->call_i32(name, args, fuel_, result, trapped, error);
        context.input = {};
        if (ok) output.swap(context.output);
    }
    if (!instance.context.owner->active() || instance.removed.load(std::memory_order_acquire)) {
        error = "WebAssembly module unavailable";
        output.clear();
        return false;
    }
    if (trapped && bindings_.on_trap) {
        bindings_.on_trap(instance.context.mod_id, error);
    }
    return ok;
}

void WasmHostService::dispatch_frame(uint32_t delta_us) {
    std::vector<std::shared_ptr<Instance>> frame_instances;
    {
        std::scoped_lock lock(mutex_);
        for (const auto& [_, instance] : instances_) {
            if (instance->has_frame_callback.load(std::memory_order_acquire)) frame_instances.push_back(instance);
        }
    }

    for (const auto& instance : frame_instances) {
        uint32_t result = 0;
        bool trapped = false;
        std::string error, output;
        if (!exchange_instance(*instance, "ark_frame", {}, std::span(&delta_us, 1), result, output, trapped, error) &&
            !trapped && instance->context.owner->active() && !instance->removed.load(std::memory_order_acquire)) {
            core::OwnerScope scope(instance->context.owner);
            instance->has_frame_callback.store(false, std::memory_order_release);
            if (bindings_.on_trap) bindings_.on_trap(instance->context.mod_id, error);
        }
    }
}

} // namespace ark::runtime
