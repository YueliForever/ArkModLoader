#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <future>
#include <iterator>
#include <memory>
#include <string>
#include <thread>

#include "ark/core/activation.hpp"
#include "host/main_thread_dispatcher.hpp"
#include "net_service/net_service.hpp"
#include "platform_bridge/platform_bridge_service.hpp"
#include "support/test_assert.hpp"
#include "support/test_files.hpp"

namespace ark::tests {

namespace fs = std::filesystem;

void test_activation_manager_store_authority() {
    files::ScopedTempDir tmp("ark_wv_manager_store");
    runtime::PlatformBridgeService bridge((tmp / "store").generic_string(), (tmp / "stage").generic_string());
    core::ModManifest manifest;
    manifest.id = "ark.mod_manager";
    manifest.capabilities = ARK_CAP_FILE_IMPORT;
    runtime::StoreWatchOptions options;
    options.ns = "demo.other";
    auto watch = [&] {
        return bridge.watch_store(manifest.id, options, {}, [](const auto&) {});
    };
    const auto external = (tmp / "external").generic_string();
    auto can_import = [&] {
        return bridge.is_confined_import_path(manifest.id, external, {}, true, false);
    };
    ARK_CHECK(!watch() && !can_import());
    ARK_CHECK(bridge.is_confined_import_path({}, external, {}, true, false));
    {
        core::OwnerScope impostor(core::issue_owner(manifest, core::Backend::Lua));
        ARK_CHECK(!watch() && !can_import());
    }
    const auto trusted = core::issue_owner(manifest, core::Backend::Lua, 0, {}, core::Authority::Manager);
    {
        core::OwnerScope manager(trusted);
        ARK_CHECK(watch() && can_import());
    }
    ARK_CHECK(bridge.active_store_watch_count() == 1);
    trusted->revoke();
    ARK_CHECK(bridge.active_store_watch_count() == 0);
}

void test_http_cancel_before_publication_and_remote_commit() {
    using namespace ark::runtime;
    files::ScopedTempDir tmp("ark_wv_http_commit");
    const auto destination = tmp / "destination.bin";
    std::ofstream(destination) << "original";
    MainThreadDispatcher dispatcher;
    dispatcher.bind_current_thread_as_main();
    std::promise<void> wrote_staging, sending, allow_get, allow_post, allow_retired;
    std::promise<std::shared_ptr<std::atomic<bool>>> handed_off;
    int delivered = 0;
    int progress = 0;
    NetService net("", [&](const std::string&, const NetRequest& request) {
        if (request.method == "POST") {
            if (request.url.ends_with("/late")) return NetResponse{200, "late body", {}};
            if (request.url.ends_with("/retire")) {
                handed_off.set_value(request.cancel_flag);
                if (allow_retired.get_future().wait_for(std::chrono::seconds(5)) != std::future_status::ready)
                    return NetResponse{0, {}, "test transport timed out"};
                return NetResponse{200, "accepted", {}};
            }
            sending.set_value();
            allow_post.get_future().wait_for(std::chrono::seconds(5));
            return NetResponse{0, {}, "disconnected"};
        }
        std::ofstream(request.download_path) << "replacement";
        for (int i = 0; i < 2048; ++i) request.on_progress(i, 2048);
        wrote_staging.set_value();
        allow_get.get_future().wait_for(std::chrono::seconds(5));
        NetResponse response{200, {}, {}};
        response.downloaded_path = request.download_path;
        return response;
    }, &dispatcher);
    net.set_allowed_download_roots({tmp.path().generic_string()});
    NetRequest download{};
    download.url = "https://cdn.example.org/file";
    download.download_path = destination.generic_string();
    std::string error;
    auto id = net.submit("demo.reader", download, error,
                         [&](uint64_t, const auto&) { ++delivered; },
                         [&](uint64_t, uint64_t amount, int64_t) {
                             ARK_EXPECT(amount == 2047);
                             ++progress;
                         });
    ARK_CHECK(id && wrote_staging.get_future().wait_for(std::chrono::seconds(5)) == std::future_status::ready);
    ARK_CHECK(dispatcher.pending_count() == 1);
    ARK_CHECK(dispatcher.drain() == 1 && progress == 1);
    auto cancelled = dispatcher.find_request(id);
    int observed = 0;
    ARK_CHECK(cancelled.subscribe([&](const RequestReceipt& receipt) {
        ARK_EXPECT(receipt.phase == RequestPhase::Cancelled);
        ++observed;
    }) != 0);
    ARK_CHECK(net.cancel_request("demo.reader", id));
    ARK_CHECK(dispatcher.drain() == 1 && observed == 1 && delivered == 0);
    ARK_CHECK(cancelled.phase() == RequestPhase::Cancelled && !net.cancel_request("demo.reader", id));
    allow_get.set_value();

    NetRequest post{};
    post.url = "https://cdn.example.org/write";
    post.method = "POST";
    auto write_id = net.submit("demo.reader", post, error, [&](uint64_t req, const NetResponse& response) {
        ARK_EXPECT(dispatcher.is_main_thread());
        ARK_EXPECT(dispatcher.find_request(req).phase() == RequestPhase::Unconfirmed);
        ARK_EXPECT(response.error == "disconnected");
        ARK_EXPECT(!net.cancel_request("demo.reader", req));
        ++delivered;
    });
    ARK_CHECK(write_id && sending.get_future().wait_for(std::chrono::seconds(5)) == std::future_status::ready);
    ARK_CHECK(!net.cancel_request("demo.reader", write_id));
    std::string content;
    std::ifstream(destination) >> content;
    ARK_CHECK(content == "original");
    allow_post.set_value();
    for (int i = 0; i < 1000 && !delivered; ++i) {
        dispatcher.drain();
        if (!delivered) std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    ARK_CHECK(delivered == 1 && progress == 1);

    // Revoke the actual instance between sending and receiving the POST.
    // The host still records the result without holding the script callback.
    core::ModManifest manifest;
    manifest.id = "demo.writer";
    manifest.capabilities = ARK_CAP_NET_ROUTE;
    const auto owner = core::issue_owner(manifest, core::Backend::Lua);
    post.url = "https://cdn.example.org/retire";
    AsyncRequest detached;
    std::weak_ptr<int> captured;
    {
        core::OwnerScope scope(owner);
        auto guard = std::make_shared<int>(1);
        captured = guard;
        const auto post_id = net.submit(manifest.id, post, error, [guard, &delivered](auto, const auto&) { ++delivered; });
        ARK_CHECK(post_id);
        detached = dispatcher.find_request(post_id);
    }
    auto sent = handed_off.get_future();
    ARK_CHECK(sent.wait_for(std::chrono::seconds(5)) == std::future_status::ready);
    auto interrupt = sent.get();
    ARK_CHECK(detached && detached.phase() == RequestPhase::AwaitingConfirmation);
    owner->revoke();
    ARK_CHECK(detached.released() && captured.expired() && interrupt && !interrupt->load());
    allow_retired.set_value();
    for (int i = 0; i < 1000 && !detached.terminal(); ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    dispatcher.drain();
    ARK_CHECK(detached.phase() == RequestPhase::Succeeded && !detached.receipt() && delivered == 1);

    // A 200 proposed on the worker does not prove that the GL decision
    // beat the confirmation deadline.
    post.url = "https://cdn.example.org/late";
    post.total_timeout_ms = 1000;
    auto late = net.submit("demo.reader", post, error, [&](uint64_t req, const NetResponse& response) {
        ARK_EXPECT(dispatcher.find_request(req).phase() == RequestPhase::Unconfirmed);
        ARK_EXPECT(!response.status && response.body.empty() && response.error == "timeout");
        ++delivered;
    });
    ARK_CHECK(late);
    for (int i = 0; i < 1000 && !dispatcher.pending_count(); ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    ARK_CHECK(dispatcher.pending_count() == 1);
    auto ticket = dispatcher.find_request(late);
    ARK_CHECK(ticket && ticket.phase() == RequestPhase::AwaitingConfirmation);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (ticket.live() && std::chrono::steady_clock::now() < deadline)
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    ARK_CHECK(!ticket.live());
    ARK_CHECK(dispatcher.drain() == 1 && delivered == 2);
    net.set_sandbox_mode(ARK_SANDBOX_OFFLINE);
    ARK_CHECK(net.set_network_mode(ARK_NET_MODE_OFFLINE, error));
    ARK_CHECK(net.register_mock("demo.reader", post, NetResponse{200, "private", {}}, error));
    const auto released = net.submit("demo.reader", post, error);
    ARK_CHECK(released && dispatcher.find_request(released).release());
    ARK_CHECK(!net.take_response("demo.reader", released, error) && error == "unknown_request");
    ARK_CHECK(std::distance(fs::directory_iterator(tmp.path()), fs::directory_iterator{}) == 1);
}

ARK_REGISTER_TEST(webview, test_activation_manager_store_authority);
ARK_REGISTER_TEST(webview, test_http_cancel_before_publication_and_remote_commit);

} // namespace ark::tests
