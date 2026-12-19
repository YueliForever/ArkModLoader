#include <algorithm>
#include <array>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <type_traits>
#include <vector>
#include <utility>

#include "ark/core/binding_profile.hpp"
#include "ark/core/loader.hpp"
#include "ark/core/native_hook_registry.hpp"
#include "ark/core/rtti_resolver.hpp"
#include "ark/core/signature_resolver.hpp"
#include "ark_api.h"
#include "game/embedded_profile_source.hpp"
#include "audio_service/audio_port.hpp"
#include "extensions/first_party_extensions.hpp"
#include "game/platform_bindings.hpp"
#include "host/c_abi_event_projection.hpp"
#include "hook_service/hook_arbitration_port.hpp"
#include "host/runtime_host.hpp"
#include "host/scene_events.hpp"
#include "host/typed_event_bus.hpp"
#include "host/reflect_host_port.hpp"
#include "script_host/lua_script_host.hpp"
#include "support/test_assert.hpp"
#include "support/test_elf.hpp"
#include "support/test_files.hpp"
#include "support/test_host_fixtures.hpp"
#include "support/test_runtime_config.hpp"
#include "ui_service/tween_engine.hpp"
#include "game/targets.hpp"
#include "game/resolved_bindings.hpp"
#include "game/views.hpp"
#include "cocos312/node_abi.hpp"
#include "host/generated/ark_events.generated.hpp"

namespace ark::tests {
namespace fs = std::filesystem;

void test_arcaea_bindings_isolation_and_loader_decomposition() {
    using namespace ark::core;
    using namespace ark::bindings;

    // 1. Standalone NativeModContextRegistry: issue, resolve, capability IDs, revoke, host restart
    {
        NativeModContextRegistry reg;
        reg.set_base_files_dir("/tmp/ark_m11_1_base");
        ARK_CHECK(reg.active_count() == 0u);

        auto rec = reg.issue_context("com.example.mod", ARK_CAP_VFS_OVERLAY, false,
                                     {"com.example.cap.custom_feature"}, 10);
        ARK_CHECK(rec != nullptr && rec->token != nullptr);
        ARK_CHECK(reg.active_count() == 1u);
        ARK_CHECK(rec->api_namespace == "com.example.mod");
        ARK_CHECK(rec->data_dir == "/tmp/ark_m11_1_base/mod_data/com.example.mod");
        ARK_CHECK(reg.has_capability_id(rec->token, "ark.cap.vfs_overlay"));
        ARK_CHECK(reg.has_capability_id(rec->token, "com.example.cap.custom_feature"));
        ARK_CHECK(!reg.has_capability_id(rec->token, "ark.cap.native_hook"));

        const auto* retired = rec->token;
        const auto owner = rec->owner;
        ARK_CHECK(reg.revoke(retired) == rec);
        rec.reset();
        ARK_CHECK(!owner->active() && !owner->permits(ARK_CAP_VFS_OVERLAY));
        ARK_CHECK(reg.resolve(retired) == nullptr);
        ARK_CHECK(!reg.has_capability_id(retired, "com.example.cap.custom_feature"));
        // A fresh loader and registry must never recycle an old opaque address.
        NativeModContextRegistry restarted;
        auto next = restarted.issue_context("com.example.mod", ARK_CAP_NATIVE_HOOK);
        ARK_CHECK(next && next->token != retired && next->owner->instance_id != owner->instance_id);
        ARK_CHECK(!restarted.resolve(retired) && !restarted.revoke(retired));
        ARK_CHECK(restarted.has_capability_id(next->token, "ark.cap.native_hook"));
        ARK_CHECK(reg.active_count() == 0u);
    }

    // 2. Standalone SceneHandleTable + runtime CAbiEventProjection bound to TypedEventBus
    {
        SceneHandleTable table;
        ark::runtime::TypedEventBus bus;
        ark::runtime::CAbiEventProjection proj;
        proj.bind(bus, &table);

        int enter_count = 0;
        int exit_count = 0;
        float dt_sum = 0.0f;

        auto on_enter = [](const ArkSceneEventInfo*, void* ud) { ++(*static_cast<int*>(ud)); };
        auto on_exit = [](const ArkSceneEventInfo*, void* ud) { ++(*static_cast<int*>(ud)); };
        auto on_frame = [](float dt, void* ud) { *static_cast<float*>(ud) += dt; };

        const uint64_t h_enter = proj.subscribe_scene_enter(1, "mod.a", on_enter, &enter_count);
        const uint64_t h_exit = proj.subscribe_scene_exit(1, "mod.a", on_exit, &exit_count);
        const uint64_t h_frame = proj.subscribe_frame_tick(1, "mod.a", on_frame, &dt_sum);
        ARK_CHECK(h_enter != 0 && h_exit != 0 && h_frame != 0);
        ARK_CHECK(proj.frame_subscriber_count() == 1u);

        int dummy_scene_a = 1;
        int dummy_scene_b = 2;
        bus.publish(ark::runtime::SceneEnterEvent{
            ark::runtime::RuntimeSceneEvent{"SongSelectScene", &dummy_scene_a, 100, false}});
        const ArkSceneHandle first = proj.last_entered_scene_handle();
        ARK_CHECK(first != ARK_INVALID_SCENE_HANDLE);
        ARK_CHECK(table.is_handle_valid(first));
        ARK_CHECK(enter_count == 1);

        bus.publish(ark::runtime::FrameTickEvent{0.25f});
        ARK_CHECK(dt_sum > 0.24f && dt_sum < 0.26f);

        bus.publish(ark::runtime::SceneExitEvent{
            ark::runtime::RuntimeSceneEvent{"SongSelectScene", &dummy_scene_a, 100, false}});
        ARK_CHECK(!table.is_handle_valid(first));
        ARK_CHECK(exit_count == 1);

        bus.publish(ark::runtime::SceneEnterEvent{
            ark::runtime::RuntimeSceneEvent{"MainMenuScene", &dummy_scene_b, 200, false}});
        const ArkSceneHandle reused = proj.last_entered_scene_handle();
        ARK_CHECK(reused != ARK_INVALID_SCENE_HANDLE);
        ARK_CHECK(reused != first);
        ARK_CHECK(!table.is_handle_valid(first));
        ARK_CHECK(table.is_handle_valid(reused));

        // The old exit can arrive after a new root has reused the native address.
        bus.publish(ark::runtime::SceneEnterEvent{
            ark::runtime::RuntimeSceneEvent{"MainMenuScene", &dummy_scene_b, 201, false}});
        const auto replacement = proj.last_entered_scene_handle();
        ARK_CHECK(replacement != reused && !table.is_handle_valid(reused));
        bus.publish(ark::runtime::SceneExitEvent{
            ark::runtime::RuntimeSceneEvent{"MainMenuScene", &dummy_scene_b, 200, false}});
        ARK_CHECK(table.is_handle_valid(replacement));
        const auto nested = table.allocate_handle("MainMenuScene", &dummy_scene_b, 201, 88);
        table.retire_slot(replacement);
        ARK_CHECK(!table.is_handle_valid(replacement) && table.is_handle_valid(nested));
        ARK_CHECK(!table.lookup_handle("MainMenuScene", &dummy_scene_b, 201, 87).handle);
        ARK_CHECK(table.lookup_handle("MainMenuScene", &dummy_scene_b, 201, 88).handle == nested);
        table.clear();
        ARK_CHECK(table.allocate_handle("Menu", &dummy_scene_a, 100) != first);
        ARK_CHECK(!table.is_handle_valid(first) && !table.is_handle_valid(replacement));

        proj.remove_subscriptions_for_owner(1);
        ARK_CHECK(proj.frame_subscriber_count() == 0u);
        bus.publish(ark::runtime::FrameTickEvent{1.0f});
        ARK_CHECK(dt_sum > 0.24f && dt_sum < 0.26f);
        proj.unbind();
    }

    // 3. Standalone CodePatchService: synthetic verified profile + multi-mod refcount + mismatch fail-closed
    {
        class PatchTestImage final : public IBinaryImage {
        public:
            PatchTestImage() {
                text_bytes_.fill(0);
                // Put 16-byte prologue with stock word 0x34000088 at offset +4
                const uint32_t words[4] = {0xA9BF7BFDu, 0x34000088u, 0x910003FDu, 0xD65F03C0u};
                std::memcpy(text_bytes_.data() + 0x100u, words, sizeof(words));
                auto prof = std::make_shared<BindingProfile>();
                prof->profile_id = "synthetic-patch-test";
                prof->platform = "android-arm64";
                prof->arch = "arm64-v8a";
                prof->build_id = "00112233445566778899aabbccddeeff";
                prof->source = "external";
                BindingSymbolEntry sym{};
                sym.rva = 0x100u;
                std::memcpy(sym.expected_bytes.data(), words, 16);
                prof->symbols.emplace("Synthetic::gate", sym);
                BindingCodePatchEntry patch{};
                patch.safe_mode_required = true;
                patch.sites.push_back(BindingCodePatchSite{"Synthetic::gate", 4u, 0x34000088u, 0xD503201Fu});
                prof->code_patches.emplace("Synthetic.gate_nop", std::move(patch));
                BindingCodePatchEntry normal_patch{};
                normal_patch.sites.push_back(
                    BindingCodePatchSite{"Synthetic::gate", 4u, 0x34000088u, 0xD503201Fu});
                prof->code_patches.emplace("Synthetic.normal_only", std::move(normal_patch));
                set_binding_profile(std::move(prof));
            }
            std::string image_name() const override { return "synthetic.so"; }
            std::string build_id() const override { return "00112233445566778899aabbccddeeff"; }
            uintptr_t base_address() const override { return 0; }
            bool supports_native_game_abi() const noexcept override { return true; }
            std::optional<SectionView> text_section() const override {
                return SectionView{".text", 0, text_bytes_.data(), text_bytes_.size()};
            }
            std::optional<SectionView> rodata_section() const override { return std::nullopt; }
            std::optional<SectionView> relro_section() const override { return std::nullopt; }
            std::optional<uintptr_t> read_relro_pointer(uintptr_t) const override { return std::nullopt; }
            void* find_exported_symbol(std::string_view) const override { return nullptr; }
            std::array<uint8_t, 512> text_bytes_{};
        };

        class InlineCapableBackend final : public IHookBackend {
        public:
            bool supports_strategy(HookStrategy s) const noexcept override {
                return s == HookStrategy::InlineCode;
            }
            HookHandle hook_vtable_slot(void**, void*) override { return {}; }
            bool unhook(const HookHandle&) override { return true; }
        };

        PatchTestImage img;
        InlineCapableBackend backend;
        ConsoleLogger logger;
        NativeHookRegistry hooks(&img, &backend, &logger);
        hooks.set_inline_hooking_enabled(true);

        CodePatchService patches(&img, &hooks);
        ARK_CHECK(patches.has_patch("Synthetic.gate_nop"));
        ARK_CHECK(patches.has_patch("Synthetic.normal_only"));
        ARK_CHECK(!patches.has_patch("Synthetic.nonexistent"));
        ARK_CHECK(patches.apply_patch("mod.one", "Synthetic.gate_nop"));
        ARK_CHECK(patches.apply_patch("mod.two", "Synthetic.gate_nop"));
        ARK_CHECK(patches.active_patch_count() == 1u);
        ARK_CHECK(patches.restore_patch("mod.one", "Synthetic.gate_nop"));
        ARK_CHECK(patches.active_patch_count() == 1u); // still held by mod.two
        patches.release_for_mod("mod.two");
        ARK_CHECK(patches.active_patch_count() == 0u);

        hooks.set_inline_hooking_enabled(false);
        hooks.set_safe_mode_code_patching_enabled(true);
        ARK_CHECK(patches.has_patch("Synthetic.gate_nop"));
        ARK_CHECK(!patches.has_patch("Synthetic.normal_only"));
        ARK_CHECK(patches.apply_patch("mod.safe", "Synthetic.gate_nop"));
        ARK_CHECK(patches.restore_patch("mod.safe", "Synthetic.gate_nop"));
        hooks.set_safe_mode_code_patching_enabled(false);
        ARK_CHECK(!patches.has_patch("Synthetic.gate_nop"));
    }

    // 4. Core-level BindingProfileLoader::has_verified_profile parity & probe_targets injection on ArkLoader
    {
        ARK_CHECK(BindingProfileLoader::has_verified_profile(nullptr, kAndroidArm64BaselineBuildId));
        ARK_CHECK(has_verified_game_profile(nullptr, kAndroidArm64BaselineBuildId));
        ARK_CHECK(!BindingProfileLoader::has_verified_profile(nullptr, "deadbeef"));

        BindingProfile ext{};
        ext.build_id = "aabbccddeeff0011";
        ext.source = "external";
        ARK_CHECK(BindingProfileLoader::has_verified_profile(&ext, "aabbccddeeff0011"));
        ARK_CHECK(has_verified_game_profile(&ext, "aabbccddeeff0011"));
        ext.source = "unmatched";
        ARK_CHECK(!BindingProfileLoader::has_verified_profile(&ext, "aabbccddeeff0011"));

        ArkLoader loader(
            std::make_unique<DummyBinaryImage>(),
            std::make_unique<WritableVTableHookBackend>(),
            std::make_unique<ConsoleLogger>(),
            std::make_unique<TempDirectoryStorage>(fs::temp_directory_path()));
        bool probe_called = false;
        (void)loader.early_init({}, {}, [&](const IBinaryImage&, const RttiResolver&) {
            probe_called = true;
            CoreTargetProbeResult r{};
            r.special_scene_count = 7;
            r.resolved_p0_targets = 4;
            r.missing_p0_targets = 1;
            r.missing_target_names.push_back("SyntheticMissingTarget");
            return r;
        });
        ARK_CHECK(probe_called);
        ARK_CHECK(loader.diagnostics().special_scene_count == 7u);
        ARK_CHECK(loader.diagnostics().resolved_p0_targets == 4u);
        ARK_CHECK(loader.diagnostics().missing_p0_targets == 1u);
        ARK_CHECK(!loader.diagnostics().healthy);
        ARK_CHECK(loader.host_api().struct_size == sizeof(ArkHostAPI));
        ARK_CHECK(loader.host_hook_api().struct_size == sizeof(ArkHostHookAPI));
        ARK_CHECK(loader.host_binding_api().struct_size == sizeof(ArkHostBindingAPI));
        ARK_CHECK(loader.host_lua_bridge_api().struct_size == sizeof(ArkHostLuaBridgeAPI));
        ARK_CHECK(loader.capabilities_api().struct_size == sizeof(ArkCapabilitiesAPI));
        loader.shutdown();
    }
}

void test_core_fabric_loader_split_and_profile_source_injection() {
    using namespace ark::bindings;
    using namespace ark::core;
    using namespace ark::runtime;

    class SyntheticProfileSource final : public IProfileSource {
    public:
        explicit SyntheticProfileSource(std::string profile_id,
                                        std::string build_id,
                                        size_t synthetic_slot_val) {
            BindingProfile p{};
            p.profile_id = std::move(profile_id);
            p.platform = "host-test";
            p.arch = "x64";
            p.build_id = std::move(build_id);
            p.game_version = "synthetic-1.0";
            p.source = "embedded";
            p.vtable_slots["SyntheticSlots.Demo"] = synthetic_slot_val;
            p.struct_offsets["SyntheticOffsets.Field"] = synthetic_slot_val * 8u;
            profiles_.push_back(std::move(p));
        }

        const std::vector<BindingProfile>& embedded_profiles() const override { return profiles_; }
        const BindingProfile* baseline_profile() const override {
            return profiles_.empty() ? nullptr : &profiles_.front();
        }

    private:
        std::vector<BindingProfile> profiles_;
    };

    // 1. Arcaea embedded profile source lives in ark_arcaea_bindings and serves all embedded profiles.
    const IProfileSource& arcaea_src = arcaea_embedded_profile_source();
    ARK_CHECK(arcaea_src.embedded_profiles().size() >= 3u);
    ARK_CHECK(arcaea_src.baseline_profile() != nullptr);
    ARK_CHECK(arcaea_src.baseline_profile()->build_id == kAndroidArm64BaselineBuildId);

    // 2. Policy-free ark_fabric works with ZERO embedded profiles when default source is shadowed to nullptr,
    //    and still loads external *.profile.json overrides cleanly.
    files::ScopedTempDir workspace("ark_core_split_profile_source_test");
    const auto& tmp = workspace.path();
    std::error_code ec;
    fs::create_directories(tmp / "profiles", ec);

    {
        BindingProfileLoader::ScopedSourceGuard no_embedded(nullptr);
        ARK_CHECK(BindingProfileLoader::default_source() == nullptr);
        ARK_CHECK(BindingProfileLoader::load_embedded_profiles().empty());
        ARK_CHECK(BindingProfileLoader::baseline_profile() == nullptr);
        ARK_CHECK(!BindingProfileLoader::has_verified_profile(nullptr, kAndroidArm64BaselineBuildId));

        // Explicit source injection bypasses the shadowed nullptr default.
        ARK_CHECK(BindingProfileLoader::baseline_profile(&arcaea_src) == arcaea_src.baseline_profile());
        ARK_CHECK(BindingProfileLoader::has_verified_profile(nullptr, kAndroidArm64BaselineBuildId, &arcaea_src));

        // External override JSON still loads when no embedded source is present.
        BindingProfile ext{};
        ext.profile_id = "host-test-00112233";
        ext.platform = "host-test";
        ext.arch = "x64";
        ext.build_id = "00112233445566778899aabbccddeeff";
        ext.vtable_slots["SyntheticSlots.External"] = 42u;
        {
            std::ofstream ofs(tmp / "profiles" / "host-test-00112233.profile.json", std::ios::binary);
            ofs << ext.to_json(false) << '\n';
        }
        const auto ext_res = BindingProfileLoader::load_for_target(
            "host-test", "x64", "00112233445566778899aabbccddeeff", (tmp / "profiles").generic_string());
        ARK_CHECK(ext_res.exact_build_match);
        ARK_CHECK(ext_res.loaded_from_external);
        ARK_CHECK(ext_res.profile && ext_res.profile->vtable_slot("SyntheticSlots.External", 0) == 42u);

        // Stack-safe FIFO out-of-order teardown & move-while-active on ScopedSourceGuard.
        SyntheticProfileSource src_a("synth-a", "1111222233334444", 11u);
        SyntheticProfileSource src_b("synth-b", "5555666677778888", 22u);
        BindingProfileLoader::ScopedSourceGuard guard_a(&src_a);
        ARK_CHECK(BindingProfileLoader::default_source() == &src_a);
        auto guard_b = std::make_unique<BindingProfileLoader::ScopedSourceGuard>(&src_b);
        ARK_CHECK(BindingProfileLoader::default_source() == &src_b);
        BindingProfileLoader::ScopedSourceGuard moved_a(std::move(guard_a));
        ARK_CHECK(!guard_a.active() && moved_a.active());
        moved_a.reset(); // Out-of-order FIFO teardown: guard_b remains head.
        ARK_CHECK(BindingProfileLoader::default_source() == &src_b);
        guard_b.reset(); // Now restored back to outer `no_embedded` (nullptr).
        ARK_CHECK(BindingProfileLoader::default_source() == nullptr);
    }
    // Outer test_main guard automatically restored after scope exit.
    ARK_CHECK(BindingProfileLoader::default_source() == &arcaea_src);

    // 3. Per-instance IProfileSource injection through RuntimeHostConfig & ArkLoader/HostApiExporter.
    {
        SyntheticProfileSource custom_src("host-test-aabbccdd", "aabbccddeeff00112233445566778899", 77u);
        auto cfg = make_test_runtime_config(tmp / "host_custom", {
            .image = std::make_unique<DummyBinaryImage>("aabbccddeeff00112233445566778899", "synthetic.so"),
        });
        cfg.arch = "x64";
        cfg.profile_source = &custom_src;

        // Even with default_source shadowed to nullptr, RuntimeHost uses its explicitly injected source.
        BindingProfileLoader::ScopedSourceGuard shadow_default(nullptr);
        RuntimeHost host;
        const auto summary = host.start(std::move(cfg));
        ARK_CHECK(host.is_started() && summary.error.empty());
        ARK_CHECK(summary.binding_profile_id == "host-test-aabbccdd");
        ARK_CHECK(summary.binding_profile_source == "embedded");
        ARK_CHECK(host.loader() != nullptr && host.loader()->profile_source() == &custom_src);

        const ArkModContext* ctx = host.loader()->issue_test_mod_context("test.profile_inject", ARK_CAP_NATIVE_HOOK);
        ARK_CHECK(ctx != nullptr);
        const auto& binding_api = host.loader()->host_binding_api();
        ARK_CHECK(binding_api.has_verified_binding_profile());
        size_t slot = 0;
        size_t offset = 0;
        ARK_CHECK(binding_api.query_vtable_slot(ctx, "SyntheticSlots.Demo", &slot) && slot == 77u);
        ARK_CHECK(binding_api.query_struct_offset(ctx, "SyntheticOffsets.Field", &offset) && offset == 77u * 8u);
        host.loader()->revoke_mod_context(ctx);
        host.shutdown();
    }

}

ARK_REGISTER_TEST(runtime_contracts, test_arcaea_bindings_isolation_and_loader_decomposition);
ARK_REGISTER_TEST(runtime_contracts, test_core_fabric_loader_split_and_profile_source_injection);

} // namespace ark::tests
