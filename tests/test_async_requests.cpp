#include "host/main_thread_dispatcher.hpp"
#include "host/typed_event_bus.hpp"
#include "host/runtime_events.hpp"
#include "support/test_assert.hpp"

#include <barrier>
#include <chrono>
#include <future>
#include <thread>
#include <vector>

namespace ark::tests {
namespace {

using namespace ark::runtime;
using namespace std::chrono_literals;

void test_request_delivery_and_backpressure() {
    MainThreadDispatcher main(1);
    main.bind_current_thread_as_main();
    core::ModManifest manifest;
    manifest.id = "task.owner";
    auto package = core::issue_owner(manifest, core::Backend::Package, main.begin_mod_generation(manifest.id));
    auto owner = core::issue_owner(manifest, core::Backend::Lua, 0, package);
    auto sibling = core::issue_owner(manifest, core::Backend::Native, 0, package);
    core::OwnerScope scope(owner);
    auto ticket = main.accept_request({}, "waveform");
    ARK_CHECK(ticket && !main.accept_request("someone.else", "waveform"));
    std::vector<AsyncRequest> held;
    for (size_t i = 1; i < main.kRequestsPerInstance; ++i) {
        auto other = main.accept_request({}, "http");
        ARK_CHECK(other);
        held.push_back(other);
    }
    {
        core::OwnerScope other(sibling);
        ARK_CHECK(!main.find_request(ticket.id()));
        ARK_CHECK(!main.accept_request({}, "other.domain"));
    }
    int progress = 0;
    for (int i = 1; i <= 10000; ++i)
        ARK_CHECK(ticket.progress([&, i] { progress = i; }));
    ARK_CHECK(main.pending_count() == 1 && !main.post([] {}));
    std::vector<int> delivered;
    uint64_t sibling_sub = 0;
    ARK_CHECK(ticket.subscribe([&](const RequestReceipt& receipt) {
        ARK_EXPECT(main.is_main_thread() && core::current_owner() == owner);
        auto visible = main.find_request(receipt.id);
        ARK_EXPECT(visible && visible.receipt().get() == &receipt);
        ARK_EXPECT(receipt.owner_generation == owner->generation);
        ARK_EXPECT(receipt.phase == RequestPhase::Succeeded && std::any_cast<int>(receipt.result) == 42);
        delivered.push_back(1);
        ARK_EXPECT(ticket.unsubscribe(sibling_sub));
        ARK_EXPECT(ticket.subscribe([&](const auto&) { delivered.push_back(4); }));
        ARK_EXPECT(ticket.cancel() == RequestCancel::Finished);
        throw std::runtime_error("subscriber");
    }));
    sibling_sub = ticket.subscribe([&](const auto&) { delivered.push_back(2); });
    ARK_CHECK(ticket.subscribe([&](const auto&) { delivered.push_back(3); }));
    ARK_CHECK(ticket.complete(RequestPhase::Succeeded, {}, 42));
    ARK_CHECK(!ticket.complete(RequestPhase::Failed) && !ticket.receipt());
    ARK_CHECK(main.pending_count() == 2 && delivered.empty());
    ARK_CHECK(main.drain() == 1 && progress == 10000 && delivered.empty());
    ARK_CHECK(main.drain() == 1 && delivered == std::vector<int>({1, 3}));
    ARK_CHECK(main.stats().exceptions_caught == 1 && !ticket.progress([] {}));
    ARK_CHECK(main.drain() == 1 && delivered == std::vector<int>({1, 3, 4}));
    ARK_CHECK(ticket.release() && !ticket.release() && !main.find_request(ticket.id()));
    owner->revoke();
    for (auto& pending : held)
        ARK_CHECK(pending.released() && pending.phase() == RequestPhase::Cancelled);
    core::OwnerScope next(sibling);
    ARK_CHECK(main.accept_request({}, "http"));
}

void test_terminal_contenders_and_deadlines() {
    MainThreadDispatcher main;
    main.bind_current_thread_as_main();
    // Race a real completion proposal with cancellation and a main-thread
    // drain. The winning record, payload and number of deliveries must agree.
    for (int i = 0; i < 128; ++i) {
        auto ticket = main.accept_request("race", "read");
        int calls = 0;
        RequestPhase seen = RequestPhase::Preparing;
        ARK_CHECK(ticket.subscribe([&](const RequestReceipt& result) {
            ++calls;
            seen = result.phase;
            ARK_EXPECT(main.is_main_thread() && ticket.receipt().get() == &result);
        }));
        std::barrier start(3);
        RequestCancel cancelled{};
        bool offered = false;
        std::thread producer([&] { start.arrive_and_wait(); offered = ticket.complete(RequestPhase::Succeeded, {}, i); });
        std::thread canceller([&] { start.arrive_and_wait(); cancelled = ticket.cancel(); });
        start.arrive_and_wait();
        main.drain();
        producer.join();
        canceller.join();
        main.drain();
        ARK_CHECK(calls == 1 && seen == ticket.phase() && ticket.receipt());
        if (cancelled == RequestCancel::Cancelled) {
            ARK_CHECK(seen == RequestPhase::Cancelled && !ticket.receipt()->result.has_value());
        } else {
            ARK_CHECK(offered && cancelled == RequestCancel::Finished && seen == RequestPhase::Succeeded);
            ARK_CHECK(std::any_cast<int>(ticket.receipt()->result) == i);
        }
        ARK_CHECK(!ticket.finish(RequestPhase::Failed) && ticket.release());
    }
    auto before = main.accept_request("timed", "decode", 0ms);
    ARK_CHECK(before && !before.commit());
    auto after = main.accept_request("timed", "launch", 20ms);
    ARK_CHECK(after.commit() && after.await_confirmation());
    ARK_CHECK(after.cancel() == RequestCancel::TooLate && !after.finish(RequestPhase::Cancelled));
    int calls = 0;
    ARK_CHECK(main.post([] { std::this_thread::sleep_for(30ms); }));
    ARK_CHECK(after.subscribe([&](const auto& r) {
        ARK_EXPECT(r.phase == RequestPhase::Unconfirmed && !r.retryable);
        ++calls;
    }));
    ARK_CHECK(after.complete(RequestPhase::Succeeded));
    main.drain();
    ARK_CHECK(before.phase() == RequestPhase::TimedOut && before.receipt()->retryable);
    ARK_CHECK(after.phase() == RequestPhase::Unconfirmed && calls == 1);
    ARK_CHECK(!after.complete(RequestPhase::Succeeded) && main.drain() == 0);
}

void test_request_retirement_and_host_completion() {
    MainThreadDispatcher main;
    core::ModManifest manifest;
    manifest.id = "song.test";
    auto owner = core::issue_owner(manifest, core::Backend::Lua, main.begin_mod_generation(manifest.id));
    AsyncRequest prepared, submitted;
    int calls = 0;
    {
        core::OwnerScope scope(owner);
        prepared = main.accept_request({}, "decode");
        submitted = main.accept_request({}, "write");
        ARK_CHECK(prepared.subscribe([&](const auto&) { ++calls; }));
        ARK_CHECK(submitted.subscribe([&](const auto&) { ++calls; }));
        ARK_CHECK(prepared.complete(RequestPhase::Succeeded) && submitted.commit());
    }
    owner->revoke();
    ARK_CHECK(prepared.phase() == RequestPhase::Cancelled && submitted.phase() == RequestPhase::Committed);
    auto next = core::issue_owner(manifest, core::Backend::Lua, main.begin_mod_generation(manifest.id));
    ARK_CHECK(!prepared.complete(RequestPhase::Succeeded));
    ARK_CHECK(submitted.complete(RequestPhase::Succeeded));
    {
        core::OwnerScope scope(next);
        ARK_CHECK(!main.find_request(submitted.id()));
        auto replacement = main.accept_request({}, "write");
        ARK_CHECK(replacement && replacement.id() != submitted.id());
        ARK_CHECK(replacement.subscribe([&](const auto&) { ++calls; }));
        ARK_CHECK(replacement.finish(RequestPhase::Succeeded));
    }
    main.drain();
    ARK_CHECK(submitted.phase() == RequestPhase::Succeeded && submitted.released() && calls == 1);
    auto early = main.accept_request("unbound", "decode");
    ARK_CHECK(early.complete(RequestPhase::Succeeded));
    main.begin_mod_generation("unbound");
    main.drain();
    ARK_CHECK(early.phase() == RequestPhase::Cancelled && early.released());
    auto cancelled = main.accept_request("unbound", "decode");
    ARK_CHECK(cancelled.complete(RequestPhase::Succeeded));
    ARK_CHECK(main.cancel_for_owner("unbound") == 1);
    ARK_CHECK(cancelled.phase() == RequestPhase::Cancelled && cancelled.released());
    auto write = main.accept_request({}, "write");
    ARK_CHECK(write.commit() && write.release());
    ARK_CHECK(write.finish(RequestPhase::Succeeded) && !write.receipt());
    auto orphan = main.accept_request({}, "write");
    ARK_CHECK(orphan.commit());
    main.clear();
    ARK_CHECK(orphan.phase() == RequestPhase::Unconfirmed && !orphan.finish(RequestPhase::Succeeded));
}

void test_request_limits_and_reentrant_retirement() {
    MainThreadDispatcher main;
    main.bind_current_thread_as_main();
    core::ModManifest manifest;
    manifest.id = "limit.test";
    auto owner = core::issue_owner(manifest, core::Backend::Lua);
    {
        core::OwnerScope scope(owner);
        for (size_t i = 0; i < main.kTasksPerInstance; ++i) ARK_CHECK(main.post([] {}));
        ARK_CHECK(!main.post([] {}));
        auto control = main.accept_request({}, "control");
        ARK_CHECK(control.complete(RequestPhase::Succeeded));
        ARK_CHECK(main.drain() == main.kDefaultDrainBudget);
        ARK_CHECK(!control.receipt() && main.pending_count() == 1);
        ARK_CHECK(main.drain() == 1);
        ARK_CHECK(control.receipt() && control.release());
    }
    std::vector<AsyncRequest> active;
    for (size_t i = 0; i < main.kMaxReservedCompletions; ++i) {
        auto ticket = main.accept_request({}, "background");
        ARK_CHECK(ticket);
        active.push_back(ticket);
    }
    ARK_CHECK(!main.accept_request({}, "full"));
    const auto oldest = active.back();
    active.pop_back();
    ARK_CHECK(oldest.finish(RequestPhase::Succeeded, {}, 17));
    for (size_t i = 0; i < main.kMaxRequestRecords; ++i) {
        auto ticket = main.accept_request({}, "background");
        ARK_CHECK(ticket && ticket.finish(RequestPhase::Succeeded, {}, i));
    }
    ARK_CHECK(oldest.released() && !oldest.receipt() && !oldest.subscribe([](const auto&) {}));
    for (auto& ticket : active) {
        ARK_CHECK(main.find_request(ticket.id()) && ticket.live());
        ARK_CHECK(ticket.retire() && !ticket.commit());
    }
    auto pending = main.accept_request({}, "release");
    AsyncRequest replacement;
    // The last capture may reenter the dispatcher from its destructor.
    auto cleanup = std::shared_ptr<void>(nullptr, [&](void*) {
        replacement = main.accept_request({}, "replacement");
        if (replacement) replacement.complete(RequestPhase::Succeeded);
    });
    ARK_CHECK(pending.subscribe([guard = std::move(cleanup)](const auto&) {}));
    main.clear();
    ARK_CHECK(pending.released() && pending.phase() == RequestPhase::Cancelled);
    ARK_CHECK(replacement && main.drain() == 1 && replacement.receipt());
}

void test_dispatcher_shutdown_and_worker_drain() {
    MainThreadDispatcher main(2);
    main.bind_current_thread_as_main();
    auto slot = main.reserve_completion();
    auto preparing = main.accept_request({}, "read");
    auto confirmed = main.accept_request({}, "submitted");
    auto orphan = main.accept_request({}, "awaiting");
    auto worker = main.accept_request({}, "running");
    ARK_CHECK(slot && confirmed.commit() && orphan.commit() && orphan.await_confirmation() && worker.commit());
    int calls = 0;
    auto listener = [&](const RequestReceipt&) { ++calls; };
    ARK_CHECK(preparing.subscribe(listener) && confirmed.subscribe(listener) && worker.subscribe(listener));
    ARK_CHECK(main.post([&] {
        main.stop_accepting();
        ARK_EXPECT(!main.workers_drained() && !main.accepting());
        ARK_EXPECT(!main.post([&] { ++calls; }));
        ARK_EXPECT(!main.post_and_wait([&](std::string*) { ++calls; return true; }));
        ARK_EXPECT(!main.reserve_completion() && !main.post_completion(std::move(slot), [&] { ++calls; }));
        ARK_EXPECT(!main.accept_request({}, "reentered") && !main.begin_mod_generation("replacement"));
        ARK_EXPECT(!worker.subscribe(listener) && !worker.progress([&] { ++calls; }));
        main.stop_accepting();
    }));
    ARK_CHECK(main.post([&] { ++calls; }));
    // The queue is saturated. Even a deferred confirmation is evidence.
    ARK_CHECK(preparing.complete(RequestPhase::Succeeded) && confirmed.complete(RequestPhase::Failed, "rejected"));
    ARK_CHECK(main.pending_count() == 4);
    std::promise<void> started, finish;
    bool settled = false;
    std::thread transport([&] {
        MainThreadDispatcher::Activity activity(&main);
        started.set_value();
        finish.get_future().wait();
        settled = worker.complete(RequestPhase::Succeeded);
    });
    started.get_future().wait();
    ARK_EXPECT(main.drain() == 1 && main.pending_count() == 0 && !main.workers_drained());
    ARK_EXPECT(preparing.phase() == RequestPhase::Cancelled && !preparing.commit());
    ARK_EXPECT(confirmed.phase() == RequestPhase::Failed && !confirmed.complete(RequestPhase::Succeeded));
    ARK_EXPECT(orphan.phase() == RequestPhase::AwaitingConfirmation && orphan.cancel() == RequestCancel::TooLate);
    ARK_EXPECT(worker.phase() == RequestPhase::Committed && worker.released() && calls == 0);
    finish.set_value();
    transport.join();
    ARK_CHECK(main.workers_drained() && settled && worker.phase() == RequestPhase::Succeeded);
    main.clear();
    ARK_CHECK(orphan.phase() == RequestPhase::Unconfirmed && !orphan.finish(RequestPhase::Succeeded));
    ARK_CHECK(!main.accept_request({}, "late") && main.drain() == 0 && calls == 0);
    ARK_CHECK(confirmed.phase() == RequestPhase::Failed && worker.phase() == RequestPhase::Succeeded);

    MainThreadDispatcher platform;
    platform.bind_current_thread_as_main();
    std::thread::id released_on;
    auto capture = std::shared_ptr<void>(nullptr, [&](void*) { released_on = std::this_thread::get_id(); });
    auto pending = platform.accept_request({}, "pending");
    ARK_CHECK(pending.subscribe([guard = std::move(capture)](const auto&) {}));
    std::thread external([&] { platform.stop_accepting(); });
    external.join();
    ARK_CHECK(!platform.accepting() && !pending.commit() && released_on == std::thread::id{});
    platform.stop_accepting();
    ARK_CHECK(released_on == std::this_thread::get_id() && pending.phase() == RequestPhase::Cancelled);
}

void test_request_shutdown_commit_race() {
    // The transport can only be interrupted if shutdown wins before commit.
    for (int i = 0; i < 64; ++i) {
        MainThreadDispatcher main;
        auto interrupt = std::make_shared<std::atomic<bool>>(false);
        auto ticket = main.accept_request({}, "write", 10s, interrupt);
        int calls = 0;
        ARK_CHECK(ticket.subscribe([&](const auto&) { ++calls; }));
        std::barrier start(2);
        bool committed = false, submitted = false;
        std::thread producer([&] {
            start.arrive_and_wait();
            committed = ticket.commit();
            if (committed) submitted = ticket.complete(RequestPhase::Succeeded);
        });
        start.arrive_and_wait();
        main.stop_accepting();
        producer.join();
        main.clear();
        ARK_CHECK(committed == submitted && interrupt->load() == !committed);
        ARK_CHECK(ticket.phase() == (committed ? RequestPhase::Succeeded : RequestPhase::Cancelled));
        ARK_CHECK(ticket.released() && !ticket.finish(RequestPhase::Failed) && calls == 0);
    }
}

void test_change_event_scope_and_deferral() {
    MainThreadDispatcher main;
    TypedEventBus events;
    events.bind_dispatcher(&main);
    int policies = 0;
    events.subscribe<SandboxChangedEvent>([&](const auto&) { ++policies; });
    events.publish(SandboxChangedEvent{});
    std::thread bootstrap_worker([&] { events.publish(SandboxChangedEvent{}); });
    bootstrap_worker.join();
    ARK_CHECK(!main.has_main_thread() && policies == 1);
    ARK_CHECK(main.drain() == 1 && policies == 2);
    auto channel = events.bind_channel<CatalogChangedEvent>();
    std::vector<EventContext> seen;
    core::ModManifest mod;
    mod.id = "change.source";
    auto owner = core::issue_owner(mod, core::Backend::Lua);
    events.subscribe<CatalogChangedEvent>([&](const CatalogChangedEvent& e) {
        ARK_EXPECT(main.is_main_thread());
        seen.push_back(events.current_event());
        if (e.revision == 1) {
            channel.publish({2});
            channel.publish({3});
            ARK_EXPECT(seen.size() == 1 && events.current_event().revision == 1);
        }
    });
    {
        core::OwnerScope scope(owner);
        events.publish(CatalogChangedEvent{1});
    }
    ARK_CHECK(events.current_event().sequence == 0 && main.pending_count() == 2);
    ARK_CHECK(main.drain() == 2 && seen.size() == 3);
    for (size_t i = 0; i < seen.size(); ++i) {
        ARK_CHECK(seen[i].owner_id == owner->owner_id && seen[i].source == "Catalog");
        ARK_CHECK(seen[i].revision == i + 1 && (i == 0 || seen[i].sequence > seen[i - 1].sequence));
    }
    std::thread worker([&] { channel.publish({4}); });
    worker.join();
    ARK_CHECK(seen.size() == 3 && main.pending_count() == 1);
    events.clear();
    events.subscribe<CatalogChangedEvent>([&](const auto&) { seen.clear(); });
    main.drain();
    ARK_CHECK(seen.size() == 3);
}

ARK_REGISTER_TEST(runtime_contracts, test_request_delivery_and_backpressure);
ARK_REGISTER_TEST(runtime_contracts, test_terminal_contenders_and_deadlines);
ARK_REGISTER_TEST(runtime_contracts, test_request_retirement_and_host_completion);
ARK_REGISTER_TEST(runtime_contracts, test_change_event_scope_and_deferral);
ARK_REGISTER_TEST(runtime_contracts, test_request_limits_and_reentrant_retirement);
ARK_REGISTER_TEST(runtime_contracts, test_dispatcher_shutdown_and_worker_drain);
ARK_REGISTER_TEST(runtime_contracts, test_request_shutdown_commit_race);

} // namespace
} // namespace ark::tests
