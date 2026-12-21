#include <algorithm>
#include <array>
#include <atomic>
#include <filesystem>
#include <memory>
#include <string>
#include <type_traits>
#include <vector>
#include <utility>

#include "ark/core/binding_profile.hpp"
#include "ark/core/loader.hpp"
#include "ark_api.h"
#include "audio_service/fmod_audio_service.hpp"
#include "chart_service/catalog_port.hpp"
#include "extensions/first_party_extensions.hpp"
#include "game/platform_bindings.hpp"
#include "game/targets.hpp"
#include "gameplay_service/gameplay_c_abi_bridge.hpp"
#include "gameplay_service/gameplay_port.hpp"
#include "gameplay_service/live_chart_port.hpp"
#include "host/kernel_modules.hpp"
#include "host/module_manifests.generated.hpp"
#include "host/module_registry.hpp"
#include "host/runtime_host.hpp"
#include "host/scene_events.hpp"
#include "host/service_locator.hpp"
#include "host/vfs_cache_port.hpp"
#include "platform_bridge/platform_bridge_service.hpp"
#include "host/registry_port.hpp"
#include "host/reflect_host_port.hpp"
#include "registry_service/registry_service.hpp"
#include "safety_service/crash_guard.hpp"
#include "song_select_service/song_select_port.hpp"
#include "support/test_assert.hpp"
#include "support/test_files.hpp"
#include "support/test_host_fixtures.hpp"
#include "support/test_runtime_config.hpp"
#include "ui_service/scene_lifecycle_port.hpp"
#include "game/resolved_bindings.hpp"
#include "audio_service/audio_port.hpp"
#include "sandbox_service/isolation_port.hpp"
#include "host/runtime_services_port.hpp"
#include "ui_service/ui_bridge_port.hpp"
#include "ui_service/ui_tree_port.hpp"
#include "ui_service/scene_lifecycle_service.hpp"
#include "gameplay_service/gameplay_context.hpp"
#include "song_select_service/song_select_service.hpp"
#include "gameplay_service/timing_port.hpp"
#include "storage_service/settings_registry.hpp"

namespace ark::tests {
namespace fs = std::filesystem;

namespace {
struct DummyPortA {
    int magic = 1337;
};

struct MissingDummyPort {
    int unused = 0;
};

template <typename T>
concept HasLoaderField = requires(const T& x) { x.loader; };
template <typename T>
concept HasRegistryField = requires(const T& x) { x.registry; };
template <typename T>
concept HasServiceGetter = requires(const T& x) { x.template service<int>(); };
template <typename T>
concept HasRequireServiceGetter = requires(const T& x) { x.template require_service<int>(); };
} // namespace

void test_narrow_service_ports_and_domain_free_host_base() {
    using namespace ark::core;
    using namespace ark::runtime;

    static_assert(std::is_abstract_v<IAudioPort>);
    static_assert(std::is_abstract_v<ICatalogPort>);
    static_assert(std::is_abstract_v<IGameplayLaunchSourcePort>);
    static_assert(std::is_abstract_v<IGameplayPort>);
    static_assert(std::is_abstract_v<ILiveChartPort>);
    static_assert(std::is_abstract_v<IGameplaySandboxPort>);
    static_assert(std::is_abstract_v<IRegistryPort>);
    static_assert(std::is_abstract_v<ISandboxIsolationPort>);
    static_assert(std::is_abstract_v<ISceneDelegateRegistryPort>);
    static_assert(std::is_abstract_v<ISongSelectPort>);
    static_assert(std::is_abstract_v<IUiBridgePort>);
    static_assert(std::is_abstract_v<IVfsCachePort>);

    // 1. Startup required_services() missing-port rejection BEFORE on_init() + atomic reverse rollback
    {
        bool up_init = false;
        bool up_shutdown = false;
        bool down_init = false;

        class UpMod final : public IRuntimeModule {
        public:
            UpMod(bool& init_flag, bool& sd_flag) : init_(init_flag), sd_(sd_flag) {}
            std::string_view id() const noexcept override { return "m93_up"; }
            bool on_init(RuntimeContext&) override {
                init_ = true;
                return true;
            }
            void shutdown() override { sd_ = true; }

        private:
            bool& init_;
            bool& sd_;
        };

        class MissingReqMod final : public IRuntimeModule {
        public:
            explicit MissingReqMod(bool& init_flag) : init_(init_flag) {}
            std::string_view id() const noexcept override { return "m93_down"; }
            std::vector<std::string_view> depends_on() const override { return {"m93_up"}; }
            std::vector<RequiredServiceSpec> required_services() const override {
                return {require_service<MissingDummyPort>("MissingDummyPort")};
            }
            bool on_init(RuntimeContext&) override {
                init_ = true;
                return true;
            }

        private:
            bool& init_;
        };

        ModuleRegistry reg;
        ARK_CHECK(reg.register_module(std::make_unique<UpMod>(up_init, up_shutdown)));
        ARK_CHECK(reg.register_module(std::make_unique<MissingReqMod>(down_init)));
        RuntimeContext ctx{};
        const auto start_res = reg.start(ctx);
        ARK_CHECK(!start_res.ok);
        ARK_CHECK(start_res.error.find("m93_down") != std::string::npos);
        ARK_CHECK(start_res.error.find("MissingDummyPort") != std::string::npos);
        ARK_CHECK(up_init);
        ARK_CHECK(!down_init);
        ARK_CHECK(up_shutdown);
        ARK_CHECK(!reg.is_started());
    }

    // 2. Satisfied required_services() + ServiceLocator::has<T>() / require<T>()
    {
        DummyPortA live_port{};
        int observed_magic = 0;

        class ProviderMod final : public IRuntimeModule {
        public:
            explicit ProviderMod(DummyPortA& p) : port_(p) {}
            std::string_view id() const noexcept override { return "m93_prov"; }
            bool on_init(RuntimeContext& ctx) override {
                ctx.publish->provide_service<DummyPortA>(&port_);
                return true;
            }

        private:
            DummyPortA& port_;
        };

        class ConsumerMod final : public IRuntimeModule {
        public:
            explicit ConsumerMod(int& out) : out_(out) {}
            std::string_view id() const noexcept override { return "m93_cons"; }
            std::vector<std::string_view> depends_on() const override { return {"m93_prov"}; }
            std::vector<RequiredServiceSpec> required_services() const override {
                return {require_service<DummyPortA>("DummyPortA")};
            }
            void bind_dependencies(const ServiceLocator& services, const core::CoreFacetBundle&) override {
                dep_ = &services.require<DummyPortA>();
            }
            bool on_init(RuntimeContext&) override {
                out_ = dep_ ? dep_->magic : 0;
                return true;
            }

        private:
            int& out_;
            DummyPortA* dep_ = nullptr;
        };

        ModuleRegistry reg;
        ARK_CHECK(reg.register_module(std::make_unique<ProviderMod>(live_port)));
        ARK_CHECK(reg.register_module(std::make_unique<ConsumerMod>(observed_magic)));
        RuntimeContext ctx{};
        const auto start_res = reg.start(ctx);
        ARK_CHECK(start_res.ok);
        ARK_CHECK(observed_magic == 1337);
        ARK_CHECK(reg.services().has<DummyPortA>());
        ARK_CHECK(&reg.services().require<DummyPortA>() == &live_port);
        reg.shutdown();
    }

    // 3. ResolvedBindings::verified_layout derived cleanly from profile + build_id
    {
        const BindingProfile baseline_prof{};
        const auto verified = bindings::ResolvedBindings::from_profile(
            nullptr, bindings::kAndroidArm64BaselineBuildId);
        const auto incomplete = bindings::ResolvedBindings::from_profile(
            &baseline_prof, bindings::kAndroidArm64BaselineBuildId);
        ARK_CHECK(incomplete && !incomplete->verified_layout);
        const auto unverified = bindings::ResolvedBindings::from_profile(
            &baseline_prof, "other-unknown-build-id");
        ARK_CHECK(verified && verified->verified_layout);
        ARK_CHECK(unverified && !unverified->verified_layout);
    }

    // 4. Missing HAL rejection + Full RuntimeHost with PlatformAdapters & all 10 pure-virtual ports
    {
        RuntimeHost bad_host;
        const auto s = bad_host.start(RuntimeHostConfig{});
        ARK_CHECK(!s.healthy && !s.error.empty() && !bad_host.is_started());
    }

    files::ScopedTempDir tmp("ark_m9_3_test");
    std::error_code ec;

    {
        bool signal_handler_wired = false;
        bool audio_adapter_called = false;
        bool platform_adapter_called = false;

        auto cfg = make_test_runtime_config(tmp, {.with_extensions = true});
        cfg.install_crash_signal_handler = [&](const std::string& p) {
            signal_handler_wired = !p.empty();
        };
        cfg.platform_adapters.set<AudioLibraryBinder>(
            kAudioLibraryBinderKey,
            [&](FmodAudioService&) {
                audio_adapter_called = true;
                return false;
            });
        cfg.platform_adapters.set<PlatformBridgeBinder>(
            kPlatformBridgeBinderKey,
            [&](PlatformBridgeService&, const std::string& staging_root, ILogger*) {
                platform_adapter_called = !staging_root.empty();
            });

        RuntimeHost host;
        const auto summary = host.start(std::move(cfg));
        ARK_CHECK(host.is_started());
        ARK_CHECK(!summary.safe_mode);
        ARK_CHECK(signal_handler_wired);
        ARK_CHECK(audio_adapter_called);
        ARK_CHECK(platform_adapter_called);
        ARK_CHECK(!summary.health("nonexistent_flag"));
        ARK_CHECK(summary.counter("nonexistent_counter") == 0);
        ARK_CHECK(summary.health("fmod") == false);

        const auto& services = host.module_registry().services();
        ARK_CHECK(services.has<IVfsCachePort>());
        ARK_CHECK(services.has<ISandboxIsolationPort>());
        ARK_CHECK(services.has<IRegistryPort>());
        ARK_CHECK(services.has<IAudioPort>());
        ARK_CHECK(services.has<IUiBridgePort>());
        ARK_CHECK(services.has<ISceneDelegateRegistryPort>());
        ARK_CHECK(services.has<ICatalogPort>());
        ARK_CHECK(services.has<IGameplayPort>());
        ARK_CHECK(services.has<ILiveChartPort>());
        ARK_CHECK(services.has<IGameplaySandboxPort>());
        ARK_CHECK(!services.has<IGameplayLaunchSourcePort>()); // Only the gameplay binding publishes this lease.
        ARK_CHECK(services.has<ISongSelectPort>());

        // Exercise narrow port contracts directly
        services.require<IVfsCachePort>().purge_cache();
        ARK_CHECK(services.require<IRegistryPort>().host_profile().api_version == ARK_API_VERSION_PACKED);
        auto* source = services.require<IGameplayPort>().launch_binding().source();
        ARK_CHECK(source);
        const auto last_song = source->last_launched_song();
        ARK_CHECK(last_song.first.empty());
        auto& scene_delegates = services.require<ISceneDelegateRegistryPort>();
        const auto first = scene_delegates.register_scene_delegate(
            "M93TestScene",
            [](void*) { return false; },
            [](const RuntimeSceneEvent&) {});
        const auto second = scene_delegates.register_scene_delegate(
            "M93TestScene", [](void*) { return true; }, [](const RuntimeSceneEvent&) {});
        ARK_CHECK(first && second && first != second);
        ARK_CHECK(!scene_delegates.unregister_scene_delegate("M93TestScene", first));
        ARK_CHECK(scene_delegates.unregister_scene_delegate("M93TestScene", second));
        ARK_CHECK(!scene_delegates.unregister_scene_delegate("M93TestScene", second));

        host.shutdown();
    }

    // 5. Real Safe Mode startup must satisfy all safe-mode modules' required_services() cleanly
    {
        const fs::path safe_tmp = tmp / "safe_mode";
        fs::create_directories(safe_tmp / "cache", ec);
        // Simulate kSafeModeThreshold consecutive incomplete boots so CrashGuard activates safe_mode
        for (uint32_t i = 0; i < CrashGuard::kSafeModeThreshold; ++i) {
            CrashGuard pre_guard((safe_tmp / "cache").generic_string());
            (void)pre_guard.begin_boot();
        }

        auto cfg = make_test_runtime_config(safe_tmp, {.with_extensions = true});

        RuntimeHost host;
        const auto summary = host.start(std::move(cfg));
        ARK_CHECK(host.is_started());
        ARK_CHECK(summary.safe_mode);
        ARK_CHECK(summary.modules_initialized == host.module_registry().module_count());
        ARK_CHECK(summary.modules_hooked < summary.modules_initialized);
        ARK_CHECK(host.module_registry().services().has<IRegistryPort>());
        ARK_CHECK(host.module_registry().services().has<ISceneDelegateRegistryPort>());
        ARK_CHECK(host.module_registry().services().has<ISongSelectPort>());
        ARK_CHECK(host.module_registry().services().has<IGameplayPort>());
        ARK_CHECK(host.module_registry().services().has<ILiveChartPort>());
        ARK_CHECK(host.module_registry().services().has<IGameplaySandboxPort>());
        host.shutdown();
    }

}

namespace {

class IDummyManifestPort {
public:
    static constexpr std::string_view kPortName = "IDummyManifestPort";
    virtual ~IDummyManifestPort() = default;
    virtual int value() const noexcept = 0;
};

class DummyManifestPortImpl final : public IDummyManifestPort {
public:
    int value() const noexcept override { return 4242; }
};

} // namespace

void test_manifest_declared_port_contracts() {
    using namespace ark::core;
    using namespace ark::runtime;

    // Port interface shape is checked across all declared ports by audit_runtime_ast.py.
    // 1. Pre-init manifest requires_ports enforcement rejects missing port BEFORE on_init() with atomic rollback
    {
        static constexpr std::array<std::string_view, 1> kUpDeps{};
        static constexpr std::array<std::string_view, 1> kDownDeps = {"m10_up"};
        static constexpr std::array<std::string_view, 1> kMissingReqs = {"IMissingManifestPort"};
        static constexpr ModuleManifest kUpManifest{
            "m10_up", ModuleKind::Kernel, {}, false, {}, {}, {}, {}, {}, {}, {}};
        static constexpr ModuleManifest kDownManifest{
            "m10_down", ModuleKind::Kernel, {}, false, kDownDeps, {}, {}, {}, {}, {}, kMissingReqs};
        (void)kUpDeps;

        bool up_init = false;
        bool up_shutdown = false;
        bool down_init = false;

        class UpMod final : public ManifestRuntimeModule {
        public:
            UpMod(bool& init_f, bool& sd_f) : ManifestRuntimeModule(kUpManifest), init_(init_f), sd_(sd_f) {}
            bool on_init(RuntimeContext&) override { init_ = true; return true; }
            void shutdown() override { sd_ = true; }
        private:
            bool& init_;
            bool& sd_;
        };
        class DownMod final : public ManifestRuntimeModule {
        public:
            explicit DownMod(bool& init_f) : ManifestRuntimeModule(kDownManifest), init_(init_f) {}
            bool on_init(RuntimeContext&) override { init_ = true; return true; }
        private:
            bool& init_;
        };

        ModuleRegistry reg;
        ARK_CHECK(reg.register_module(std::make_unique<UpMod>(up_init, up_shutdown)));
        ARK_CHECK(reg.register_module(std::make_unique<DownMod>(down_init)));
        RuntimeContext ctx{};
        const auto res = reg.start(ctx);
        ARK_CHECK(!res.ok);
        ARK_CHECK(res.error.find("m10_down") != std::string::npos);
        ARK_CHECK(res.error.find("IMissingManifestPort") != std::string::npos);
        ARK_CHECK(up_init);
        ARK_CHECK(!down_init);
        ARK_CHECK(up_shutdown);
        ARK_CHECK(!reg.is_started());
    }

    // 2. Post-init manifest provides_ports enforcement rejects module that forgot to publish its declared port
    {
        static constexpr std::array<std::string_view, 1> kDeps = {"m10_base"};
        static constexpr std::array<std::string_view, 1> kProv = {"IUnpublishedManifestPort"};
        static constexpr ModuleManifest kBaseManifest{
            "m10_base", ModuleKind::Kernel, {}, false, {}, {}, {}, {}, {}, {}, {}};
        static constexpr ModuleManifest kForgotManifest{
            "m10_forgot", ModuleKind::Kernel, {}, false, kDeps, {}, {}, {}, {}, kProv, {}};

        bool base_shutdown = false;
        bool forgot_init = false;
        bool forgot_shutdown = false;

        class BaseMod final : public ManifestRuntimeModule {
        public:
            explicit BaseMod(bool& sd) : ManifestRuntimeModule(kBaseManifest), sd_(sd) {}
            void shutdown() override { sd_ = true; }
        private:
            bool& sd_;
        };
        class ForgotMod final : public ManifestRuntimeModule {
        public:
            ForgotMod(bool& in, bool& sd) : ManifestRuntimeModule(kForgotManifest), in_(in), sd_(sd) {}
            bool on_init(RuntimeContext&) override { in_ = true; return true; }
            void shutdown() override { sd_ = true; }
        private:
            bool& in_;
            bool& sd_;
        };

        ModuleRegistry reg;
        ARK_CHECK(reg.register_module(std::make_unique<BaseMod>(base_shutdown)));
        ARK_CHECK(reg.register_module(std::make_unique<ForgotMod>(forgot_init, forgot_shutdown)));
        RuntimeContext ctx{};
        const auto res = reg.start(ctx);
        ARK_CHECK(!res.ok);
        ARK_CHECK(res.error.find("m10_forgot") != std::string::npos);
        ARK_CHECK(res.error.find("IUnpublishedManifestPort") != std::string::npos);
        ARK_CHECK(forgot_init);
        ARK_CHECK(forgot_shutdown);
        ARK_CHECK(base_shutdown);
        ARK_CHECK(!reg.is_started());
    }

    // 3. Satisfied manifest provides_ports -> requires_ports handshake via provide_port<T>()
    {
        static constexpr std::array<std::string_view, 1> kPorts = {"IDummyManifestPort"};
        static constexpr ModuleManifest kProvManifest{
            "m10_prov", ModuleKind::Kernel, {}, false, {}, {}, {}, {}, {}, kPorts, {}};
        static constexpr ModuleManifest kConsManifest{
            "m10_cons", ModuleKind::Kernel, {}, false, {}, {}, {}, {}, {}, {}, kPorts};

        DummyManifestPortImpl impl;
        int observed = 0;

        class ProvMod final : public ManifestRuntimeModule {
        public:
            explicit ProvMod(IDummyManifestPort& p) : ManifestRuntimeModule(kProvManifest), port_(p) {}
            bool on_init(RuntimeContext& ctx) override {
                ctx.publish->provide_port<IDummyManifestPort>(&port_);
                return true;
            }
        private:
            IDummyManifestPort& port_;
        };
        class ConsMod final : public ManifestRuntimeModule {
        public:
            explicit ConsMod(int& out) : ManifestRuntimeModule(kConsManifest), out_(out) {}
            void bind_dependencies(const ServiceLocator& services, const core::CoreFacetBundle&) override {
                dep_ = &services.require<IDummyManifestPort>();
            }
            bool on_init(RuntimeContext&) override {
                out_ = dep_ ? dep_->value() : 0;
                return true;
            }
        private:
            int& out_;
            IDummyManifestPort* dep_ = nullptr;
        };

        ModuleRegistry reg;
        // No named predecessor or link edge. The required port must establish ordering.
        ARK_CHECK(reg.register_module(std::make_unique<ConsMod>(observed)));
        ARK_CHECK(reg.register_module(std::make_unique<ProvMod>(impl)));
        RuntimeContext ctx{};
        const auto res = reg.start(ctx);
        ARK_CHECK(res.ok);
        ARK_CHECK(observed == 4242);
        ARK_CHECK(reg.has_port("IDummyManifestPort"));
        reg.shutdown();
    }

    // An optional capability orders a present provider before its consumer and
    // releases the consumer first. A missing provider affects only that capability.
    {
        static constexpr std::array<std::string_view, 1> kPort{"IDummyManifestPort"};
        static constexpr std::array<std::string_view, 1> kOrder{"before"};
        static constexpr std::array<std::string_view, 1> kLink{"link_only"};
        static constexpr ModuleManifest consumer{
            .id = "use", .depends_on = kOrder, .private_depends = kLink, .optional_ports = kPort};
        static constexpr ModuleManifest provider{.id = "alt", .provides_ports = kPort};
        static constexpr ModuleManifest duplicate{.id = "another", .provides_ports = kPort};
        static constexpr ModuleManifest before{.id = "before"};
        static constexpr ModuleManifest linked{.id = "link_only"};
        static constexpr std::array<std::string_view, 1> kBackEdge{"use"};
        static constexpr ModuleManifest cycle{.id = "cycle", .depends_on = kBackEdge, .provides_ports = kPort};

        class OptionalConsumer final : public ManifestRuntimeModule {
        public:
            OptionalConsumer(int& observed, std::string& log)
                : ManifestRuntimeModule(consumer), observed_(observed), log_(log) {}
            void bind_dependencies(const ServiceLocator& services, const CoreFacetBundle&) override {
                dep_ = services.get<IDummyManifestPort>();
            }
            bool on_init(RuntimeContext&) override {
                observed_ = dep_ ? dep_->value() : 0;
                return true;
            }
            void shutdown() override { log_ += "use "; }
        private:
            int& observed_;
            std::string& log_;
            IDummyManifestPort* dep_ = nullptr;
        };
        class OptionalProvider final : public ManifestRuntimeModule {
        public:
            explicit OptionalProvider(std::string& log) : ManifestRuntimeModule(provider), log_(log) {}
            bool on_init(RuntimeContext& ctx) override {
                ctx.publish->provide_port<IDummyManifestPort>(&port_);
                return true;
            }
            void shutdown() override { log_ += "alt "; }
        private:
            DummyManifestPortImpl port_;
            std::string& log_;
        };

        int observed = -1;
        std::string log;
        RuntimeContext ctx{};
        ModuleRegistry reg;
        ARK_CHECK(reg.register_module(std::make_unique<OptionalConsumer>(observed, log)));
        const auto alone = reg.start(ctx);
        ARK_CHECK(alone.ok && alone.degraded_modules.empty() && observed == 0);
        reg.shutdown();
        log.clear();
        ARK_CHECK(reg.register_module(std::make_unique<OptionalProvider>(log)));
        ARK_CHECK(reg.register_module(std::make_unique<ManifestRuntimeModule>(before)));
        ARK_CHECK(reg.register_module(std::make_unique<ManifestRuntimeModule>(linked)));
        const auto all = reg.start(ctx);
        ARK_CHECK(all.ok && observed == 4242);
        ARK_CHECK((all.startup_order == std::vector<std::string>{"alt", "before", "use", "link_only"}));
        reg.shutdown();
        ARK_CHECK(log == "use alt ");
        ARK_CHECK(reg.register_module(std::make_unique<ManifestRuntimeModule>(duplicate)));
        const auto bad = reg.start(ctx);
        ARK_CHECK(!bad.ok && bad.error.find("duplicate provider") != std::string::npos);
        reg.clear();
        ARK_CHECK(reg.register_module(std::make_unique<OptionalConsumer>(observed, log)));
        ARK_CHECK(reg.register_module(std::make_unique<ManifestRuntimeModule>(cycle)));
        const auto cyclic = reg.start(ctx);
        ARK_CHECK(!cyclic.ok && cyclic.error.find("cycle") != std::string::npos);
    }

    // 4. Full RuntimeHost startup satisfies every provides_ports and requires_ports across all 27 kernel manifests
    {
        files::ScopedTempDir workspace("ark_m10_1_ports");
        const auto& tmp = workspace.path();

        auto cfg = make_test_runtime_config(tmp, {.with_extensions = true});

        RuntimeHost host;
        const auto summary = host.start(std::move(cfg));
        ARK_CHECK(host.is_started());
        ARK_CHECK(!summary.safe_mode);

        size_t total_ports = 0;
        for (const ModuleManifest* mf : manifests::kAllManifests) {
            for (const auto port : mf->provides_ports) {
                ARK_CHECK(host.module_registry().has_port(port));
                ++total_ports;
            }
            for (const auto port : mf->requires_ports) {
                ARK_CHECK(host.module_registry().has_port(port));
            }
        }
        ARK_CHECK(total_ports > 0u);
        ARK_CHECK(host.module_registry().has_port(IGameplayPort::kPortName));
        ARK_CHECK(host.module_registry().has_port(ILiveChartPort::kPortName));
        ARK_CHECK(host.module_registry().has_port(IGameplaySandboxPort::kPortName));
        host.shutdown();
    }
}

void test_strongly_typed_module_deps_and_narrow_core_facets() {
    using namespace ark::core;
    using namespace ark::runtime;

    // 1. Compile-time contract: RuntimeContext has no god-object loader/registry fields
    //    and IModulePublisher is strictly write-only (no service/require_service read hatches).
    static_assert(!HasLoaderField<RuntimeContext>,
                  "RuntimeContext must not expose raw ArkLoader*");
    static_assert(!HasRegistryField<RuntimeContext>,
                  "RuntimeContext must not expose raw ModuleRegistry*");
    static_assert(requires(const RuntimeContext& c) {
                      c.publish;
                      c.rtti_class_count;
                      c.has_rtti();
                      c.build_id;
                  },
                  "RuntimeContext must expose write-only publish + value diagnostics");
    static_assert(!HasServiceGetter<IModulePublisher>,
                  "IModulePublisher must be write-only");
    static_assert(!HasRequireServiceGetter<IModulePublisher>,
                  "IModulePublisher must be write-only");

    // 2. LoaderCoreFacets adapts ArkLoader into all 6 narrow core facets cleanly.
    files::ScopedTempDir workspace("ark_m12_2_facets");
    const auto& tmp = workspace.path();

    {
        ArkLoader loader(
            std::make_unique<DummyBinaryImage>(),
            std::make_unique<WritableVTableHookBackend>(),
            std::make_unique<ConsoleLogger>(),
            std::make_unique<TempDirectoryStorage>(tmp));
        LoaderCoreFacets facets(loader);
        const CoreFacetBundle bundle = facets.bundle();
        ARK_CHECK(bundle.hook != nullptr);
        ARK_CHECK(bundle.rtti != nullptr);
        ARK_CHECK(bundle.vfs != nullptr);
        ARK_CHECK(bundle.mod_bus != nullptr);
        ARK_CHECK(bundle.code_patch != nullptr);
        ARK_CHECK(bundle.network_mode != nullptr);

        ARK_CHECK(&bundle.hook->hook_registry() == &loader.hook_registry());
        ARK_CHECK(&bundle.rtti->rtti_resolver() == &loader.resolver());
        ARK_CHECK(bundle.rtti->total_rtti_classes() == loader.diagnostics().total_rtti_classes);
        ARK_CHECK(&bundle.vfs->vfs() == &loader.vfs());
        ARK_CHECK(&bundle.mod_bus->mod_bus() == &loader.mod_bus());

        bundle.network_mode->set_network_mode(ARK_NET_MODE_COMMUNITY);
        ARK_CHECK(loader.network_mode() == ARK_NET_MODE_COMMUNITY);
        ARK_CHECK(bundle.network_mode->network_mode() == ARK_NET_MODE_COMMUNITY);

        // 3. A custom module can explicitly refresh a late optional service
        //    without repeating its original binding work.
        struct LateOptService {
            int tag = 2026;
        };
        int seen_in_init = -1;
        int seen_in_hooks = -1;
        int seen_in_ready = -1;
        bool facet_seen = false;

        class EarlyConsumer final : public IRuntimeModule {
        public:
            EarlyConsumer(int& init_v, int& hooks_v, int& ready_v, bool& facet_v)
                : init_v_(init_v), hooks_v_(hooks_v), ready_v_(ready_v), facet_v_(facet_v) {}
            std::string_view id() const noexcept override { return "m12_2_early"; }
            void bind_dependencies(const ServiceLocator& services, const CoreFacetBundle& f) override {
                ARK_EXPECT(net_ == nullptr);
                late_ = services.get<LateOptService>();
                net_ = f.network_mode;
            }
            void bind_late_services(const ServiceLocator& services) override {
                ARK_EXPECT(!late_);
                late_ = services.get<LateOptService>();
            }
            bool on_init(RuntimeContext&) override {
                init_v_ = late_ ? late_->tag : 0;
                facet_v_ = (net_ != nullptr && net_->network_mode() == ARK_NET_MODE_COMMUNITY);
                return true;
            }
            bool install_hooks(RuntimeContext&) override {
                hooks_v_ = late_ ? late_->tag : 0;
                return true;
            }
            void on_runtime_ready(RuntimeContext&) override {
                ready_v_ = late_ ? late_->tag : 0;
            }

        private:
            int& init_v_;
            int& hooks_v_;
            int& ready_v_;
            bool& facet_v_;
            LateOptService* late_ = nullptr;
            INetworkModeFacet* net_ = nullptr;
        };

        class LateProvider final : public IRuntimeModule {
        public:
            explicit LateProvider(LateOptService& s) : svc_(s) {}
            std::string_view id() const noexcept override { return "m12_2_late"; }
            std::vector<std::string_view> depends_on() const override { return {"m12_2_early"}; }
            bool on_init(RuntimeContext& ctx) override {
                ctx.publish->provide_service(&svc_);
                return true;
            }

        private:
            LateOptService& svc_;
        };

        LateOptService late_svc{};
        ModuleRegistry reg;
        reg.bind_core_facets(bundle);
        ARK_CHECK(reg.register_module(std::make_unique<EarlyConsumer>(
            seen_in_init, seen_in_hooks, seen_in_ready, facet_seen)));
        ARK_CHECK(reg.register_module(std::make_unique<LateProvider>(late_svc)));

        RuntimeContext ctx{};
        const auto res = reg.start(ctx);
        ARK_CHECK(res.ok);
        ARK_CHECK(facet_seen);
        ARK_CHECK(seen_in_init == 0);
        ARK_CHECK(seen_in_hooks == 2026);
        reg.notify_runtime_ready(ctx);
        ARK_CHECK(seen_in_ready == 2026);
        reg.shutdown();
    }

    // 4. Generated ModuleManifest metadata captures core_facets & optional_ports cleanly.
    const auto* cabi_mf = manifests::find_module_manifest("c_abi_bridge");
    ARK_CHECK(cabi_mf != nullptr);
    ARK_CHECK(std::ranges::find(cabi_mf->core_facets, "mod_bus") != cabi_mf->core_facets.end());
    const auto* gp_mf = manifests::find_module_manifest("gameplay");
    ARK_CHECK(gp_mf != nullptr);
    ARK_CHECK(std::ranges::find(gp_mf->optional_ports, "IAudioPort") != gp_mf->optional_ports.end());
    ARK_CHECK(std::ranges::find(gp_mf->core_facets, "rtti") != gp_mf->core_facets.end());

}

ARK_REGISTER_TEST(runtime_contracts, test_narrow_service_ports_and_domain_free_host_base);
ARK_REGISTER_TEST(runtime_contracts, test_manifest_declared_port_contracts);
ARK_REGISTER_TEST(runtime_contracts, test_strongly_typed_module_deps_and_narrow_core_facets);

} // namespace ark::tests
