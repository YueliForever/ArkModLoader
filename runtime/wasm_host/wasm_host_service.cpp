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

// A frame snapshot or an import may keep borrowing the service bindings
// after the corresponding instance has detached from the lookup table.
struct ServiceBorrow {
    explicit ServiceBorrow(std::atomic<size_t>& count) : count_(count) { ++count_; }
    ~ServiceBorrow() { --count_; }
    std::atomic<size_t>& count_;
};

bool reserve_memory(std::atomic<uint32_t>& pool, uint32_t amount) {
    uint32_t used = pool.load(std::memory_order_relaxed);
    while (amount <= IWasmHostPort::kMaxMemoryMiB - used) {
        if (pool.compare_exchange_weak(used, used + amount,
                                       std::memory_order_acq_rel,
                                       std::memory_order_relaxed)) {
            return true;
        }
    }
    return false;
}

} // namespace

struct WasmHostService::Instance {
    Instance(std::vector<uint8_t> bytes, core::OwnerToken owner,
             const WasmImportBindings& bindings,
             std::shared_ptr<std::atomic<uint32_t>> reserved_pool)
        : module(std::make_unique<WasmModule>(std::move(bytes))),
          reserved_memory_pool(std::move(reserved_pool)) {
        context.mod_id = owner->mod_id;
        context.owner = std::move(owner);
        context.bindings = &bindings;
    }

    ~Instance() {
        // A standalone embed can detach from inside an import. The last
        // shared borrow then owns cleanup, including the guest's linear memory.
        // Managed instances have already returned their resources.
        if (memory_mib && context.owner->resource_count()) context.owner->revoke();
        module.reset();
        if (budget_bytes_reserved > 0 && context.owner) {
            if (auto* ledger = context.owner->budget_if_allocated()) {
                ledger->release(core::BudgetBucket::WasmVmBytes, budget_bytes_reserved);
            }
            budget_bytes_reserved = 0;
        }
        if (reserved_memory_pool && memory_mib > 0) {
            reserved_memory_pool->fetch_sub(memory_mib, std::memory_order_relaxed);
        }
    }

    std::unique_ptr<WasmModule> module;
    std::shared_ptr<std::atomic<uint32_t>> reserved_memory_pool;
    WasmImportContext context;
    std::atomic_flag executing{};
    uint32_t memory_mib = 0;
    uint64_t budget_bytes_reserved = 0;
    std::atomic<bool> ready{false};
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
    for (const auto& [_, instance] : retired) instance->context.owner->invalidate();
}

bool WasmHostService::calls_drained() const {
    std::unique_lock lock(mutex_, std::try_to_lock);
    return lock.owns_lock() && borrows_.load() == 0;
}

bool WasmHostService::load(std::string_view mod_id, const std::filesystem::path& root,
                           std::string_view entry, uint32_t memory_mib, uint32_t capabilities,
                           std::string& error) {
    ServiceBorrow borrow(borrows_);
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
    ServiceBorrow borrow(borrows_);
    error.clear();
    if (mod_id.empty() || bytes.size() > kMaxBinaryBytes ||
        memory_mib == 0 || memory_mib > kMaxMemoryMiB) {
        error = "Invalid WebAssembly module id, size, or memory limit";
        return false;
    }

    auto owner = core::current_owner();
    const bool standalone = !owner;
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
    if (!scope.entered()) {
        error = "WebAssembly activation stopped";
        return false;
    }
    auto instance = std::make_shared<Instance>(std::move(bytes), owner, bindings_, reserved_memory_mib_);
    {
        std::scoped_lock lock(mutex_);
        if (instances_.contains(mod_id)) {
            error = "WebAssembly module already loaded";
            return false;
        }
        if (!reserve_memory(*reserved_memory_mib_, memory_mib)) {
            (void)owner->budget().record_violation(core::BudgetRejectCode::GlobalVmMemoryExceeded, 1);
            error = "Global WebAssembly linear memory budget exhausted";
            return false;
        }
        const uint64_t req_bytes = static_cast<uint64_t>(memory_mib) * 1024ull * 1024ull;
        if (owner->budget().try_reserve(core::BudgetBucket::WasmVmBytes, req_bytes) != core::BudgetRejectCode::Ok) {
            reserved_memory_mib_->fetch_sub(memory_mib, std::memory_order_relaxed);
            error = "WebAssembly instance or global memory budget exhausted";
            return false;
        }
        instance->memory_mib = memory_mib;
        instance->budget_bytes_reserved = req_bytes;
        instances_.emplace(std::string(mod_id), instance);
    }

    core::CrashBreadcrumb::Scope breadcrumb(mod_id, "wasm.init");
    instance->context.begin({});
    if (!instance->module->instantiate(memory_mib * kPagesPerMiB, instance->context, error) ||
        !owner->active() || !instance->module->initialize(fuel_, error) || !owner->active()) {
        // On a managed failure the package executor still needs the failed
        // child and its dependencies for rollback.
        if (standalone) unload(mod_id);
        if (error.empty()) error = "WebAssembly module was unloaded during initialization";
        return false;
    }
    instance->has_frame_callback = instance->module->has_export("ark_frame");
    instance->ready.store(true, std::memory_order_release);
    return true;
}

void WasmHostService::unload(std::string_view mod_id) {
    ServiceBorrow borrow(borrows_);
    std::shared_ptr<Instance> retired;
    {
        std::scoped_lock lock(mutex_);
        const auto current = instances_.find(mod_id);
        if (current == instances_.end()) return;
        if (core::current_owner() && core::current_owner() != current->second->context.owner) return;
        retired = std::move(current->second);
        retired->context.owner->invalidate();
        instances_.erase(current);
    }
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
    ServiceBorrow borrow(borrows_);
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
                                        bool& trapped, std::string& error, bool frame) {
    core::OwnerScope scope(instance.context.owner);
    if (!scope.entered() || !instance.ready.load(std::memory_order_acquire)) {
        error = "WebAssembly module unavailable";
        return false;
    }
    // A guest has one stack and one exchange buffer. Never wait on an
    // invocation that might itself be calling back into this host.
    if (instance.executing.test_and_set(std::memory_order_acquire)) {
        error = "WebAssembly module busy";
        return false;
    }
    struct ReturnStack {
        Instance& instance;
        ~ReturnStack() {
            instance.context.input = {};
            instance.executing.clear(std::memory_order_release);
        }
    } release{instance};
    auto& context = instance.context;
    context.begin(input);
    core::CrashBreadcrumb::Scope breadcrumb(context.mod_id, "wasm.callback");
    uint32_t candidate = 0;
    const bool ok = instance.module->call_i32(name, args, fuel_, candidate, trapped, error);
    if (!context.owner->active()) {
        error = "WebAssembly module unavailable";
        return false;
    }
    if (ok) {
        result = candidate;
        output.swap(context.output);
    } else if (trapped || frame) {
        if (trapped) {
            (void)context.owner->budget().record_violation(core::BudgetRejectCode::WatchdogExceeded, 3);
        } else if (frame) {
            (void)context.owner->budget().record_violation(core::BudgetRejectCode::WatchdogExceeded, 1);
        }
        if (!trapped) instance.has_frame_callback.store(false, std::memory_order_release);
        if (bindings_.on_trap) bindings_.on_trap(context.mod_id, error);
    }
    return ok;
}

void WasmHostService::dispatch_frame(uint32_t delta_us) {
    ServiceBorrow borrow(borrows_);
    std::vector<std::shared_ptr<Instance>> frame_instances;
    {
        std::scoped_lock lock(mutex_);
        for (const auto& [_, instance] : instances_) {
            if (instance->has_frame_callback.load(std::memory_order_acquire)) frame_instances.push_back(instance);
        }
    }

    for (const auto& instance : frame_instances) {
        if (instance->context.owner && !instance->context.owner->should_run_frame_callback()) {
            continue;
        }
        uint32_t result = 0;
        bool trapped = false;
        std::string error, output;
        (void)exchange_instance(*instance, "ark_frame", {}, std::span(&delta_us, 1),
                                result, output, trapped, error, true);
    }
}

} // namespace ark::runtime
