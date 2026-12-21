#include <algorithm>
#include <chrono>
#include <memory>
#include <mutex>
#include <string>
#include <vector>
#include <utility>

#include "ark/core/json.hpp"
#include "ark/core/trace_marker.hpp"
#include "ark_api.h"
#include "host/c_abi_event_projection.hpp"
#include "host/module_manifests.generated.hpp"
#include "host/module_registry.hpp"
#include "host/runtime_host.hpp"
#include "host/scene_events.hpp"
#include "host/script_engine.hpp"
#include "host/typed_event_bus.hpp"
#include "ipc_service/ipc_bridge_service.hpp"
#include "safety_service/crash_guard.hpp"
#include "script_host/lua_script_host.hpp"
#include "support/test_assert.hpp"
#include "support/test_files.hpp"
#include "support/test_host_fixtures.hpp"
#include "support/test_runtime_config.hpp"
#include "host/generated/ark_events.generated.hpp"
#include "game/targets.hpp"

namespace ark::tests {

void test_crash_guard_boot_stability_handoff() {
    using namespace ark::core;
    using namespace ark::runtime;

    files::ScopedTempDir workspace("ark_crash_guard_handoff");
    const auto& tmp = workspace.path();

    auto make_cfg = [&]() {
        auto cfg = make_test_runtime_config(tmp, {.auto_provision_builtin_manager = true});
        return cfg;
    };

    // 1. Normal boot reaching MainMenuScene clears boot_sentinel via mark_boot_stable(),
    //    so even 4 consecutive normal sessions never trip Safe Mode!
    for (int boot = 0; boot < 4; ++boot) {
        RuntimeHost host;
        const auto summary = host.start(make_cfg());
        ARK_CHECK(host.is_started() && summary.error.empty());
        ARK_CHECK(!summary.safe_mode);

        int fake_scene = 1;
        const RuntimeSceneEvent sev{"MainMenuScene", &fake_scene, 100u + static_cast<uint32_t>(boot), false};
        host.module_registry().events().publish(PostSceneEnterEvent{sev});
        host.shutdown();
    }

    // 2. Repeated incomplete boots (never reaching MainMenuScene/SongSelectScene) trip Safe Mode,
    //    and once in Safe Mode, entering MainMenuScene must NOT silently auto-clear Safe Mode.
    for (uint32_t crash = 0; crash < CrashGuard::kSafeModeThreshold; ++crash) {
        RuntimeHost host;
        const auto summary = host.start(make_cfg());
        ARK_CHECK(host.is_started() && summary.error.empty());
        host.shutdown();
    }
    {
        RuntimeHost host;
        const auto summary = host.start(make_cfg());
        ARK_CHECK(host.is_started() && summary.error.empty());
        ARK_CHECK(summary.safe_mode);

        int fake_scene = 2;
        host.module_registry().events().publish(
            PostSceneEnterEvent{RuntimeSceneEvent{"MainMenuScene", &fake_scene, 200u, false}});
        host.module_registry().events().publish(
            PostSceneEnterEvent{RuntimeSceneEvent{"SongSelectScene", &fake_scene, 201u, false}});
        std::string err;
        ARK_CHECK(host.lua_host()->execute_script(
            "ark.mod_manager", 0, "assert(ark.manager.crash_status().safe_mode == true)", &err));
        host.shutdown();
    }
    // Subsequent boot must STILL be in Safe Mode since Safe Mode was never explicitly exited.
    {
        RuntimeHost host;
        const auto summary = host.start(make_cfg());
        ARK_CHECK(host.is_started() && summary.error.empty());
        ARK_CHECK(summary.safe_mode);
        host.shutdown();
    }

}

void test_frame_hot_observability_and_atrace_markers() {
    using namespace ark::core;
    using namespace ark::runtime;

    struct RecordingTraceSink final : public ITraceSink {
        bool enabled = true;
        std::vector<std::string> events;
        int depth = 0;
        int max_depth = 0;

        bool is_enabled() const noexcept override { return enabled; }
        void begin_section(const char* name) noexcept override {
            ++depth;
            if (depth > max_depth) max_depth = depth;
            events.emplace_back(std::string("B:") + (name ? name : ""));
        }
        void end_section() noexcept override {
            --depth;
            events.emplace_back("E");
        }
    };

    // 1. Disabled & null sink emit zero trace events; enabled sink pairs nested sections & bounds long labels
    {
        RecordingTraceSink sink;
        sink.enabled = false;
        TraceMarker::ScopedSinkGuard guard(&sink);
        ARK_CHECK(!TraceMarker::is_enabled());
        {
            ScopedTraceSection s1("ark.frame");
            ScopedTraceSection s2("lua.on_frame", "mod.silent");
            ARK_CHECK(!s1.active());
            ARK_CHECK(!s2.active());
        }
        ARK_CHECK(sink.events.empty());

        sink.enabled = true;
        ARK_CHECK(TraceMarker::is_enabled());
        {
            ScopedTraceSection outer("ark.frame");
            ARK_CHECK(outer.active());
            {
                const std::string long_id(200, 'x');
                ScopedTraceSection inner("lua.on_frame", long_id);
                ARK_CHECK(inner.active());
            }
        }
        ARK_CHECK(sink.depth == 0);
        ARK_CHECK(sink.max_depth == 2);
        ARK_CHECK(sink.events.size() == 4u);
        ARK_CHECK(sink.events[0] == "B:ark.frame");
        ARK_CHECK(sink.events[1].starts_with("B:lua.on_frame:xxxx"));
        ARK_CHECK(sink.events[1].size() == 2u + ScopedTraceSection::kMaxLabelBytes - 1u);
        ARK_CHECK(sink.events[2] == "E");
        ARK_CHECK(sink.events[3] == "E");
    }
    ARK_CHECK(TraceMarker::sink() == nullptr);

    // 2. End-to-end RuntimeHost::handle_director_frame emits ATrace markers + per-mod frame metrics + ark.metrics JSON-RPC
    {
        files::ScopedTempDir workspace("ark_m117_obs");
        const auto& tmp = workspace.path();

        auto cfg = make_test_runtime_config(tmp, {.with_extensions = true});

        RuntimeHost host;
        const auto sum = host.start(std::move(cfg));
        ARK_CHECK(sum.error.empty() && host.is_started());

        std::string err;
        ARK_CHECK(host.lua_host()->execute_script(
            "obs.lua_mod", 0,
            "local t = 0\n"
            "ark.events.on_frame(function(dt)\n"
            "  local tmp = {dt, dt * 2}\n"
            "  t = t + tmp[1]\n"
            "end)\n",
            &err));

        int native_calls = 0;
        const uint64_t native_h = host.c_abi_event_projection().subscribe_frame_tick(
            77, "obs.native_mod",
            [](float /*dt*/, void* ud) { ++(*static_cast<int*>(ud)); }, &native_calls);
        ARK_CHECK(native_h != 0);

        RecordingTraceSink trace_sink;
        {
            TraceMarker::ScopedSinkGuard guard(&trace_sink);
            for (int i = 0; i < 5; ++i) {
                host.handle_director_frame(1.0f / 60.0f);
            }
        }
        ARK_CHECK(native_calls == 5);
        ARK_CHECK(trace_sink.depth == 0);

        auto has_event = [&](std::string_view ev) {
            return std::find(trace_sink.events.begin(), trace_sink.events.end(), ev) !=
                   trace_sink.events.end();
        };
        ARK_CHECK(has_event("B:ark.frame"));
        ARK_CHECK(has_event("B:ark.frame.drain"));
        ARK_CHECK(has_event("B:ark.lua.frame"));
        ARK_CHECK(has_event("B:lua.on_frame:obs.lua_mod"));
        ARK_CHECK(has_event("B:ark.cabi.frame"));
        ARK_CHECK(has_event("B:native.on_frame:obs.native_mod"));

        const auto metrics = host.lua_host()->mod_metrics("obs.lua_mod");
        ARK_CHECK(metrics.has_value());
        ARK_CHECK(metrics->frame_callback_count == 5u);
        ARK_CHECK(metrics->callback_count >= 6u); // 1 load + 5 frame ticks
        ARK_CHECK(metrics->total_frame_time_us <= metrics->total_time_us);
        ARK_CHECK(metrics->max_frame_time_us <= metrics->max_call_time_us);
        ARK_CHECK(metrics->last_frame_time_ms >= 0.0);
        ARK_CHECK(metrics->avg_frame_time_ms >= 0.0);
        ARK_CHECK(metrics->total_alloc_bytes > 0u);

        // Verify ark.metrics JSON-RPC exposes total_frame_time_us & max_frame_time_us
        {
            IpcJsonRpcRouter router;
            router.bind_script_host(host.lua_host(), nullptr);
            router.set_session_token("obs-test-token");
            const std::string hs = router.process_request_json(
                1, R"({"jsonrpc":"2.0","id":1,"method":"ark.handshake","params":{"protocol_version":"1.0","token":"obs-test-token"}})");
            ARK_CHECK(hs.find("\"authenticated\":true") != std::string::npos);
            const std::string mjson = router.process_request_json(
                1, R"({"jsonrpc":"2.0","id":2,"method":"ark.metrics","params":{}})");
            ARK_CHECK(mjson.find("\"obs.lua_mod\"") != std::string::npos);
            ARK_CHECK(mjson.find("\"total_frame_time_us\"") != std::string::npos);
            ARK_CHECK(mjson.find("\"max_frame_time_us\"") != std::string::npos);
            ARK_CHECK(mjson.find("\"frame_callback_count\":5") != std::string::npos);
        }

        host.c_abi_event_projection().unsubscribe_frame_tick(77, native_h);
        host.shutdown();
    }

    // 3. Frame-hot FastChannel & ModBus binary throughput sanity check (CI-safe generous threshold)
    {
        TypedEventBus bus;
        EventSubscriptionScope subs;
        uint64_t bus_hits = 0;
        subs.subscribe_raw<FrameTickEvent>(
            bus, [](void* ctx, const FrameTickEvent&) { ++(*static_cast<uint64_t*>(ctx)); }, &bus_hits, 0);
        auto ch = bus.bind_channel<FrameTickEvent>();
        constexpr uint64_t kIters = 64;
        for (uint64_t i = 0; i < kIters; ++i) {
            ch.publish(FrameTickEvent{0.016f});
        }
        ARK_CHECK(bus_hits == kIters);

        ModBus mb;
        uint64_t bin_hits = 0;
        mb.subscribe_binary_c(
            "obs.bin", "ark.obs.tick",
            [](const ArkModBinaryEvent* ev, void* ud) {
                if (ev && ev->struct_size == sizeof(uint64_t)) {
                    ++(*static_cast<uint64_t*>(ud));
                }
            },
            &bin_hits);
        uint64_t seq = 0;
        for (uint64_t i = 0; i < 32; ++i) {
            ++seq;
            ARK_CHECK(mb.publish_binary("obs.sender", "ark.obs.tick", 1u, &seq, sizeof(seq)) == 1u);
        }
        ARK_CHECK(bin_hits == 32u);
    }
}

void test_phased_boot_and_atrace_observability() {
    using namespace ark::core;
    using namespace ark::runtime;

    // 1. Verify all generated manifests carry valid boot_phase (0/1/2) & monotonic dependency ordering
    size_t p0_cnt = 0, p1_cnt = 0, p2_cnt = 0;
    for (const ModuleManifest* m : manifests::kAllManifests) {
        ARK_CHECK(m != nullptr);
        ARK_CHECK(m->boot_phase <= 2u);
        if (m->boot_phase == 0u) ++p0_cnt;
        else if (m->boot_phase == 1u) ++p1_cnt;
        else ++p2_cnt;
        for (const std::string_view dep_id : m->depends_on) {
            const ModuleManifest* dep = manifests::find_module_manifest(dep_id);
            ARK_CHECK(dep != nullptr);
            if (dep) ARK_CHECK(dep->boot_phase <= m->boot_phase);
        }
    }
    ARK_CHECK(p0_cnt > 0 && p1_cnt > 0 && p2_cnt > 0);
    ARK_CHECK(p0_cnt + p1_cnt + p2_cnt == manifests::kAllManifests.size());

    struct RecordingTraceSink final : ITraceSink {
        std::mutex mu;
        std::vector<std::string> begins;
        size_t ends = 0;
        bool is_enabled() const noexcept override { return true; }
        void begin_section(const char* name) noexcept override {
            std::lock_guard lock(mu);
            begins.emplace_back(name ? name : "");
        }
        void end_section() noexcept override {
            std::lock_guard lock(mu);
            ++ends;
        }
        bool has(std::string_view label) {
            std::lock_guard lock(mu);
            return std::find(begins.begin(), begins.end(), label) != begins.end();
        }
    };

    files::ScopedTempDir workspace("ark_test_phased_boot_m12_7");
    const auto& tmp = workspace.path();

    // 2. Synchronous phased boot captures complete balanced ATrace hierarchy & timing metrics
    {
        RecordingTraceSink sink;
        TraceMarker::ScopedSinkGuard guard(&sink);

        auto cfg = make_test_runtime_config(tmp / "sync");

        RuntimeHost host;
        const auto s = host.start(std::move(cfg));
        ARK_CHECK(host.is_started() && s.error.empty());
        ARK_CHECK(!host.module_registry().has_pending_deferred_hooks());
        ARK_CHECK(s.boot_timings.phase0_modules == p0_cnt);
        ARK_CHECK(s.boot_timings.phase1_modules == p1_cnt);
        ARK_CHECK(s.boot_timings.phase2_modules == p2_cnt);
        ARK_CHECK(!s.boot_timings.phase1_deferred_to_gl_ready);
        ARK_CHECK(s.boot_timings.phase1_hooks_completed);
        ARK_CHECK(sink.has("ark.boot"));
        ARK_CHECK(sink.has("ark.boot.early_init"));
        ARK_CHECK(sink.has("ark.boot.binding_coverage"));
        ARK_CHECK(sink.has("ark.boot.module_init"));
        ARK_CHECK(sink.has("ark.boot.phase0_hooks"));
        ARK_CHECK(sink.has("ark.boot.phase1_hooks"));
        ARK_CHECK(sink.has("ark.boot.phase2_hooks"));
        ARK_CHECK(sink.has("ark.boot.script_host"));
        ARK_CHECK(sink.has("ark.boot.runtime_ready"));
        ARK_CHECK(sink.has("ark.boot.extensions"));
        ARK_CHECK(sink.has("ark.boot.initial_mods"));
        ARK_CHECK(sink.begins.size() == sink.ends);
        host.shutdown();
    }

    // 3. Boot-0 installs at start(). Boot-1 and Boot-2 wait for notify_gl_ready().
    {
        RecordingTraceSink sink;
        TraceMarker::ScopedSinkGuard guard(&sink);

        auto cfg = make_test_runtime_config(tmp / "deferred");
        cfg.defer_phase1_hooks_to_gl_ready = true;

        RuntimeHost host;
        const auto s = host.start(std::move(cfg));
        ARK_CHECK(host.is_started() && s.error.empty());
        ARK_CHECK(s.boot_timings.phase1_deferred_to_gl_ready);
        ARK_CHECK(!s.boot_timings.phase1_hooks_completed);
        ARK_CHECK(host.module_registry().has_pending_deferred_hooks());
        ARK_CHECK(sink.has("ark.boot.phase0_hooks"));
        ARK_CHECK(!sink.has("ark.boot.phase1_hooks"));
        ARK_CHECK(!sink.has("ark.boot.phase2_hooks"));

        host.notify_gl_ready();
        ARK_CHECK(!host.module_registry().has_pending_deferred_hooks());
        ARK_CHECK(host.summary().boot_timings.phase1_hooks_completed);
        ARK_CHECK(sink.has("ark.boot.gl_ready"));
        ARK_CHECK(sink.has("ark.boot.phase1_hooks"));
        ARK_CHECK(sink.has("ark.boot.phase2_hooks"));

        ARK_CHECK(sink.begins.size() == sink.ends);
        host.shutdown();
    }

}

ARK_REGISTER_TEST(runtime_contracts, test_crash_guard_boot_stability_handoff);
ARK_REGISTER_TEST(runtime_contracts, test_frame_hot_observability_and_atrace_markers);
ARK_REGISTER_TEST(runtime_contracts, test_phased_boot_and_atrace_observability);

} // namespace ark::tests
