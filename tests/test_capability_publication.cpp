#include <algorithm>
#include <atomic>
#include <memory>
#include <string>
#include <thread>
#include <vector>
#include <utility>

#include "support/test_assert.hpp"
#include "host/capability_graph.hpp"

namespace ark::tests {

void test_capability_snapshot_publication() {
    using namespace ark::runtime;
    CapabilitySnapshot source;
    CapabilityGraph kernel;
    auto& mod = kernel.modules.emplace_back();
    mod.module_id = "kernel";
    mod.stage = ModuleStage::WaitingForGl;
    auto& service = mod.capability_statuses.emplace_back();
    service.capability = "kernel_service";
    service.active = true;
    source.submit_modules(kernel);
    const auto initial = source.load();
    ARK_CHECK(initial && initial->version == 1 && !initial->has_capability("kernel_service"));
    source.submit_modules(kernel);
    ARK_CHECK(initial == source.load());

    ModuleCapabilityStatus provider;
    provider.module_id = "one";
    provider.active_capabilities = {"shared", "kernel_service"};
    ARK_CHECK(!source.add_registered({"unowned"}));
    {
        CapabilitySnapshot::Registration rejected(&source);
        ARK_CHECK(source.add_registered({"failed_init"}));
    }
    {
        CapabilitySnapshot::Registration init(&source);
        ARK_CHECK(source.add_registered({"direct", "direct"}));
        ARK_CHECK(source.load() == initial);
        init.attach(provider);
    }
    const auto old = source.submit_external(provider);
    const auto pin = source.load();
    ARK_CHECK(pin->version == 2 && pin->has_capability("shared") && pin->has_capability("direct"));
    ARK_CHECK(!pin->has_capability("failed_init") && !pin->has_capability("kernel_service"));
    const auto replacement = source.submit_external(provider);
    ARK_CHECK(replacement != old && pin == source.load() && !source.withdraw("one", old));
    provider.module_id = "two";
    provider.active_capabilities = {"shared"};
    const auto second = source.submit_external(provider);
    ARK_CHECK(source.withdraw("one", replacement));
    ARK_CHECK(source.load()->has_capability("shared") && !source.load()->has_capability("direct"));
    ARK_CHECK(source.withdraw("two", second) && !source.load()->has_capability("shared"));
    ARK_CHECK(pin->has_capability("direct") && !initial->has_capability("shared"));

    bool reentered = false;
    source.submit_host({}, [&](const CapabilityGraph& view) {
        if (!reentered) {
            reentered = true;
            source.submit_external(provider);
        }
        CapabilityStatus decision;
        decision.capability = "derived";
        decision.active = view.has_capability("shared");
        return decision;
    });
    ARK_CHECK(source.load()->has_capability("derived"));
    mod.stage = ModuleStage::GlReady;
    source.submit_modules(kernel);
    ARK_CHECK(source.load()->has_capability("kernel_service"));
    source.scene_changed(4, true);
    const auto scene = source.load();
    source.scene_changed(3, false);
    source.scene_changed(4, true);
    ARK_CHECK(source.load() == scene && scene->scene_active && scene->scene_generation == 4);
    source.stop();
    const auto stopped = source.load();
    source.stop();
    source.scene_changed(5, true);
    source.submit_modules(kernel);
    ARK_CHECK(!source.submit_external(provider));
    ARK_CHECK(stopped == source.load() && stopped->version == scene->version + 1);
    ARK_CHECK(stopped->modules.empty() && stopped->active_capabilities.empty() && !stopped->scene_active);
}

void test_capability_concurrent_readers() {
    using namespace ark::runtime;
    CapabilitySnapshot source;
    source.submit_modules({});
    std::atomic<unsigned> ready = 0;
    std::atomic<bool> done = false, violated = false;
    std::vector<std::thread> readers;
    for (int i = 0; i < 4; ++i) {
        readers.emplace_back([&] {
            uint64_t last = 0;
            ++ready;
            do {
                const auto view = source.load();
                const bool enabled = view->has_capability("enabled");
                if (view->version < last || enabled != view->is_module_active("producer") ||
                    enabled != (view->find_capability("enabled") != nullptr) ||
                    enabled != (view->version % 2 == 0)) violated = true;
                last = view->version;
            } while (!done);
        });
    }
    while (ready != 4) std::this_thread::yield();
    ModuleCapabilityStatus node;
    node.module_id = "producer";
    node.active_capabilities = {"enabled"};
    for (int i = 0; i < 1000; ++i) {
        const auto token = source.submit_external(node);
        if (!source.withdraw("producer", token)) violated = true;
    }
    done = true;
    for (auto& reader : readers) reader.join();
    ARK_CHECK(!violated && source.load()->version == 2001);
}

ARK_REGISTER_TEST(runtime_contracts, test_capability_snapshot_publication);
ARK_REGISTER_TEST(runtime_contracts, test_capability_concurrent_readers);

} // namespace ark::tests
