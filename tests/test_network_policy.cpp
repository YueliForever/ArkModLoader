#include <algorithm>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <future>
#include <map>
#include <memory>
#include <string>
#include <thread>
#include <vector>
#include <utility>

#include "ark/core/binding_profile.hpp"
#include "ark/core/json.hpp"
#include "ark_api.h"
#include "ark_net_api.h"
#include "game/platform_bindings.hpp"
#include "graphics_service/graphics_media_service.hpp"
#include "host/main_thread_dispatcher.hpp"
#include "host/runtime_host.hpp"
#include "host/script_engine.hpp"
#include "net_service/net_service.hpp"
#include "host/registry_port.hpp"
#include "registry_service/registry_service.hpp"
#include "sandbox_service/isolation_port.hpp"
#include "sandbox_service/online_sync_isolator.hpp"
#include "script_host/lua_script_host.hpp"
#include "support/test_assert.hpp"
#include "support/test_files.hpp"
#include "support/test_host_fixtures.hpp"
#include "support/test_lua_host.hpp"
#include "support/test_runtime_config.hpp"
#include "ark/core/crypto.hpp"
#include "game/resolved_bindings.hpp"
#include "game/targets.hpp"

namespace ark::tests {
namespace fs = std::filesystem;

void test_community_net_transport_and_isolator() {
    using namespace ark::core;
    using namespace ark::runtime;
    namespace fs = std::filesystem;

    // Official URL detection, Community Mode transport & OnlineSyncIsolator semantics
    {
        // Official URL detection (including uppercase & userinfo)
        ARK_CHECK(NetService::is_official_url("https://auth.lowiro.com/login"));
        ARK_CHECK(NetService::is_official_url("https://AUTH.LOWIRO.COM:443/login"));
        ARK_CHECK(NetService::is_official_url("https://user:pass@arcapi-v3.lowiro.com/steeptennis/40/score/song"));
        ARK_CHECK(NetService::is_official_url("https://lowiro.com/"));
        ARK_CHECK(!NetService::is_official_url("https://community.example.org/api"));
        ARK_CHECK(!NetService::is_official_url("https://lowiro.com.evil.test/api"));
        ARK_CHECK(OnlineSyncIsolator::is_official_server_url("https://arcapi-v3.lowiro.com/steeptennis/40/score/song"));
        ARK_CHECK(!OnlineSyncIsolator::is_official_server_url("https://community.example.org/score/song"));

        // Verify HttpClient::send router hook priority strictly exceeds OnlineSyncIsolator's 1000
        static_assert(NetService::kSendRouterHookPriority > 1000,
                      "NetService HttpClient::send router must run before OnlineSyncIsolator (1000)");

        // Config file community_server + community_policy + network_mode + live worker transport
        files::ScopedTempDir config_dir("ark_community_net");
        const fs::path tmp_cfg = config_dir / "community.cfg";
        {
            std::ofstream ofs(tmp_cfg, std::ios::trunc);
            ofs << "# Community server config\n";
            ofs << "community_server arc.community https://community.example.org/api https://auth.community.example.org\n";
            ofs << "community_policy allow_mod_endpoints 1\n";
            ofs << "community_policy allow_custom_song_scores 1\n";
            ofs << "community_policy allow_modified_gameplay_scores 0\n";
            ofs << "community_policy allow_cloud_sync_custom_songs 0\n";
            ofs << "network_mode community\n";
        }
        std::string captured_url;
        NetService net(tmp_cfg.generic_string(),
                       [&](const std::string& url, const NetRequest&) -> NetResponse {
                           captured_url = url;
                           return NetResponse{200, R"({"server":"community"})", ""};
                       });

        ARK_CHECK(net.network_mode() == ARK_NET_MODE_COMMUNITY);
        auto prof = net.community_server_profile();
        ARK_CHECK(prof.has_value() && prof->id == "arc.community" &&
                  prof->api_origin == "https://community.example.org/api" &&
                  prof->auth_origin == "https://auth.community.example.org" &&
                  prof->allow_mod_endpoints && prof->allow_custom_song_scores &&
                  !prof->allow_modified_gameplay_scores && !prof->allow_cloud_sync_custom_songs);

        // Managed community routes rewrite official prefixes automatically
        auto rw_api = net.rewrite_url_if_routed("https://arcapi-v3.lowiro.com/steeptennis/40/score/song");
        auto rw_auth = net.rewrite_url_if_routed("https://auth.lowiro.com/login");
        ARK_CHECK(rw_api.has_value() && *rw_api == "https://community.example.org/api/score/song");
        ARK_CHECK(rw_auth.has_value() && *rw_auth == "https://auth.community.example.org/login");

        // Even with ARK_SANDBOX_OFFLINE active, Community Mode allows live transport to `"community"` endpoint!
        net.set_sandbox_mode(ARK_SANDBOX_OFFLINE);
        std::string err;
        const uint64_t req_id = net.submit("demo.mod", NetRequest{"community", "GET", "/v1/ping", ""}, err);
        ARK_CHECK(req_id != 0);
        std::optional<NetResponse> resp;
        std::string state;
        for (int tries = 0; tries < 200 && !resp; ++tries) {
            resp = net.take_response("demo.mod", req_id, state);
            if (!resp) std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        ARK_CHECK(resp.has_value() && resp->status == 200 &&
                  captured_url == "https://community.example.org/api/v1/ping");

        // Switching to Offline mode removes community routes and enforces mock-only transport
        ARK_CHECK(net.set_network_mode(ARK_NET_MODE_OFFLINE, err));
        ARK_CHECK(!net.rewrite_url_if_routed("https://arcapi-v3.lowiro.com/steeptennis/40/score/song").has_value());
        ARK_CHECK(net.submit("demo.mod", NetRequest{"community", "GET", "/v1/ping", ""}, err) == 0);

        // Wire NetService <-> OnlineSyncIsolator + RegistryService and verify isolation semantics
        OnlineSyncIsolator iso;
        RegistryService registry;
        net.set_network_mode_changed_callback(
            [&](ArkNetworkMode mode, const std::optional<CommunityServerProfile>& cp) {
                CommunityIsolationPolicy pol{};
                if (mode == ARK_NET_MODE_COMMUNITY && cp.has_value()) {
                    pol.active = true;
                    pol.server_id = cp->id;
                    pol.api_origin = cp->api_origin;
                    pol.allow_custom_song_scores = cp->allow_custom_song_scores;
                    pol.allow_modified_gameplay_scores = cp->allow_modified_gameplay_scores;
                    pol.allow_cloud_sync_custom_songs = cp->allow_cloud_sync_custom_songs;
                }
                iso.set_network_mode(mode, pol);
                registry.set_network_mode(mode, (mode == ARK_NET_MODE_COMMUNITY && cp) ? cp->id : std::string{});
            });

        iso.set_sandbox_mode(ARK_SANDBOX_OFFLINE);
        ARK_CHECK(iso.register_protected_song("custom_song_1"));

        // Official mode: strict wall blocks custom song, forces NOT SAVED, strips cloud sync
        net.set_sandbox_mode(ARK_SANDBOX_STANDARD);
        ARK_CHECK(net.set_network_mode(ARK_NET_MODE_OFFICIAL, err));
        net.set_sandbox_mode(ARK_SANDBOX_OFFLINE);

        // Offline gameplay isolation must leave ordinary non-official ModNet requests online.
        NetRequest mod_request{};
        mod_request.url = "https://cdn.community.example/offline-sandbox-check";
        const uint64_t mod_request_id = net.submit("demo.mod", std::move(mod_request), err);
        ARK_CHECK(mod_request_id != 0);
        std::optional<NetResponse> mod_response;
        std::string mod_request_state;
        for (int tries = 0; tries < 200 && !mod_response; ++tries) {
            mod_response = net.take_response("demo.mod", mod_request_id, mod_request_state);
            if (!mod_response) std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        ARK_CHECK(mod_response.has_value() && mod_response->status == 200 &&
                  captured_url == "https://cdn.community.example/offline-sandbox-check");

        iso.begin_gameplay_session("custom_song_1");
        ARK_CHECK(iso.should_force_result_not_saved("custom_song_1"));
        ARK_CHECK(iso.should_block_online_submit("custom_song_1", 0));
        ARK_CHECK(iso.should_exclude_from_cloud_sync("custom_song_1"));
        ARK_CHECK(iso.should_block_http_score_upload(
            "https://arcapi-v3.lowiro.com/steeptennis/40/score/song", "custom_song_1"));

        // Community mode (allow_custom_song_scores=1, allow_modified_gameplay_scores=0, allow_cloud=0)
        ARK_CHECK(net.set_network_mode(ARK_NET_MODE_COMMUNITY, err));
        ARK_CHECK(iso.network_mode() == ARK_NET_MODE_COMMUNITY && iso.runtime_status().community_mode_active);
        iso.begin_gameplay_session("custom_song_1");
        // An allowed community destination does not grant a native SQLite write.
        ARK_CHECK(iso.should_force_result_not_saved("custom_song_1"));
        ARK_CHECK(iso.block_native_write("custom_song_1"));
        ARK_CHECK(!iso.should_block_online_submit("custom_song_1", 0));
        ARK_CHECK(!iso.should_block_http_score_upload(
            "https://community.example.org/api/score/song", "custom_song_1"));
        // Cloud sync still strips custom song because allow_cloud_sync_custom_songs == false
        ARK_CHECK(iso.should_exclude_from_cloud_sync("custom_song_1"));
        // IRONCLAD WALL: Even in Community Mode, an unrouted *.lowiro.com or spoofed host is ALWAYS blocked!
        ARK_CHECK(iso.should_block_http_score_upload(
            "https://arcapi-v3.lowiro.com/steeptennis/40/score/song", "custom_song_1"));
        ARK_CHECK(iso.should_block_http_score_upload(
            "https://community.example.org.spoof.test/api/score/song", "custom_song_1"));

        // Gameplay mutation still forces NOT SAVED & blocks community submit when allow_modified_gameplay_scores == false
        iso.mark_session_modified("practice_seek");
        ARK_CHECK(iso.should_force_result_not_saved("custom_song_1"));
        ARK_CHECK(iso.should_block_online_submit("custom_song_1", 0));
        ARK_CHECK(iso.should_block_http_score_upload(
            "https://community.example.org/api/score/song", "custom_song_1"));

        // Direct fail-closed rejection if someone passes a *.lowiro.com api_origin to OnlineSyncIsolator
        CommunityIsolationPolicy evil_pol{true, "evil", "https://arcapi-v3.lowiro.com/steeptennis/40", true, true, true};
        iso.set_network_mode(ARK_NET_MODE_COMMUNITY, evil_pol);
        ARK_CHECK(iso.network_mode() == ARK_NET_MODE_OFFICIAL && !iso.runtime_status().community_mode_active);
    }
}

void test_community_net_lua_policy_and_lock() {
    using namespace ark::core;
    using namespace ark::runtime;

    {
        files::ScopedTempDir tmp("ark_comm_lua_lock");
        std::string err;
        NetService net((tmp / "net.cfg").generic_string(),
                       [](const std::string&, const NetRequest&) -> NetResponse {
                           return NetResponse{200, "{}", ""};
                       });
        OnlineSyncIsolator iso;
        RegistryService registry;
        net.set_network_mode_changed_callback(
            [&](ArkNetworkMode mode, const std::optional<CommunityServerProfile>& cp) {
                CommunityIsolationPolicy pol{};
                if (mode == ARK_NET_MODE_COMMUNITY && cp.has_value()) {
                    pol.active = true;
                    pol.server_id = cp->id;
                    pol.api_origin = cp->api_origin;
                    pol.allow_custom_song_scores = cp->allow_custom_song_scores;
                    pol.allow_modified_gameplay_scores = cp->allow_modified_gameplay_scores;
                    pol.allow_cloud_sync_custom_songs = cp->allow_cloud_sync_custom_songs;
                }
                iso.set_network_mode(mode, pol);
                registry.set_network_mode(mode, (mode == ARK_NET_MODE_COMMUNITY && cp) ? cp->id : std::string{});
            });
        iso.set_sandbox_mode(ARK_SANDBOX_OFFLINE);
        ARK_CHECK(iso.register_protected_song("custom_song_1"));

        // Lua ark.net.* community APIs + ark.registry.host_profile() integration
        ark::tests::TestLuaBindings sb{};
        sb.net = &net;
        sb.registry = &registry;
        ark::tests::TestLuaHost lua(sb);
        lua.set_mod_capabilities("unpriv.mod", ARK_CAP_NONE);
        ARK_CHECK(lua.execute_script("unpriv.mod", 10, R"(
            local ok = ark.net.set_mode("offline")
            assert(not ok)
            local ok2 = ark.net.set_community_profile({ id = "c1", api_origin = "https://c1.example.org" })
            assert(not ok2)
            assert(ark.net.is_official_url("https://auth.lowiro.com/x") == true)
            assert(ark.net.is_official_url("https://c1.example.org/x") == false)
        )", &err));

        lua.set_mod_capabilities("community.mod", ARK_CAP_NET_ROUTE);
        ARK_CHECK(lua.execute_script("community.mod", 20, R"(
            -- Rejects lowiro.com destination
            local bad_ok = ark.net.set_community_profile({
                id = "bad.srv",
                api_origin = "https://arcapi-v3.lowiro.com/steeptennis/40"
            })
            assert(not bad_ok)

            local ok = assert(ark.net.set_community_profile({
                id = "srv.open",
                name = "Open Community",
                api_origin = "https://open.example.org/api",
                auth_origin = "https://auth.open.example.org",
                allow_custom_song_scores = true,
                allow_modified_gameplay_scores = true,
                allow_cloud_sync_custom_songs = true,
                activate = true
            }))
            assert(ok == true)
            assert(ark.net.get_mode() == "community")
            local p = assert(ark.net.get_community_profile())
            assert(p.id == "srv.open" and p.allow_custom_song_scores == true and p.allow_modified_gameplay_scores == true)
            local hp = ark.registry.host_profile()
            assert(hp.network_mode == "community" and hp.community_server_id == "srv.open")
        )", &err));
        ARK_CHECK(!iso.should_exclude_from_cloud_sync("custom_song_1"));
        ARK_CHECK(!iso.should_block_http_score_upload("https://open.example.org/api/score/song", "custom_song_1"));
        // Still blocked for official *.lowiro.com even with all community flags true!
        ARK_CHECK(iso.should_block_http_score_upload(
            "https://arcapi-v3.lowiro.com/steeptennis/40/score/song", "custom_song_1"));

        // Automated play (Autoplay / Replay playback) ALWAYS forces NOT SAVED and blocks submission,
        // even on a community server with allow_modified_gameplay_scores = true!
        iso.begin_gameplay_session("sayonarahatsukoi");
        ARK_CHECK(!iso.should_force_result_not_saved("sayonarahatsukoi"));
        iso.latch_chart_not_saved("input_pipeline_autoplay");
        ARK_CHECK(iso.should_force_result_not_saved("sayonarahatsukoi"));
        ARK_CHECK(iso.should_block_online_submit("sayonarahatsukoi", 0));
        ARK_CHECK(iso.should_block_http_score_upload("https://open.example.org/api/score/song", "sayonarahatsukoi"));

        iso.begin_gameplay_session("sayonarahatsukoi");
        iso.latch_chart_not_saved("replay:playback");
        ARK_CHECK(iso.should_force_result_not_saved("sayonarahatsukoi"));
        ARK_CHECK(iso.should_block_online_submit("sayonarahatsukoi", 0));
        ARK_CHECK(iso.should_block_http_score_upload("https://open.example.org/api/score/song", "sayonarahatsukoi"));

        // Unregistering owning mod reverts network mode cleanly back to Official!
        lua.remove_callbacks_for_mod("community.mod");
        ARK_CHECK(net.network_mode() == ARK_NET_MODE_OFFICIAL);
        ARK_CHECK(!net.community_server_profile().has_value());
        ARK_CHECK(iso.network_mode() == ARK_NET_MODE_OFFICIAL);
        ARK_CHECK(registry.host_profile().network_mode == ARK_NET_MODE_OFFICIAL);

        // A locked community profile pins network mode and routes every official host
        // through the community origin, including Lowiro subdomains without a named route.
        CommunityServerProfile forced_profile{};
        forced_profile.id = "test.community_lock";
        forced_profile.api_origin = "https://community.example.org/api";
        forced_profile.auth_origin = "https://auth.community.example.org";
        ARK_CHECK(net.configure_community_server("test.community_lock", forced_profile, true, err, /*lock_mode=*/true));
        ARK_CHECK(net.network_mode() == ARK_NET_MODE_COMMUNITY);
        ARK_CHECK(!net.set_network_mode(ARK_NET_MODE_OFFICIAL, err));
        ARK_CHECK(!net.set_network_mode(ARK_NET_MODE_OFFLINE, err));
        const auto fallback_route = net.rewrite_url_if_routed(
            "https://unlisted.lowiro.com/community-check?token=local");
        ARK_CHECK(fallback_route.has_value() &&
                  *fallback_route == "https://community.example.org/api/community-check?token=local");
        NetRequest official_request{};
        official_request.url = "https://unlisted.lowiro.com/blocked";
        ARK_CHECK(net.submit("demo.mod", std::move(official_request), err) == 0);
        net.unregister_mod("test.community_lock");
        ARK_CHECK(net.network_mode() == ARK_NET_MODE_OFFICIAL);
    }
}

void test_network_sdk_overhaul_and_c_abi_ark_net() {
    using namespace ark::core;
    using namespace ark::runtime;
    namespace fs = std::filesystem;

    // 1. RFC 1918 LAN HTTP & dynamic URL validation + *.lowiro.com wall
    ARK_CHECK(NetService::is_valid_base_url("https://community.charts.example/api"));
    ARK_CHECK(NetService::is_valid_base_url("http://127.0.0.1:8080/api"));
    ARK_CHECK(NetService::is_valid_base_url("http://localhost:3000"));
    ARK_CHECK(NetService::is_valid_base_url("http://192.168.1.50:8080/api"));
    ARK_CHECK(NetService::is_valid_base_url("http://10.0.0.8:9000"));
    ARK_CHECK(NetService::is_valid_base_url("http://172.16.4.12:8000"));
    ARK_CHECK(!NetService::is_valid_base_url("http://172.32.0.1:8000"));
    ARK_CHECK(!NetService::is_valid_base_url("http://public.example.com/api"));
    ARK_CHECK(NetService::is_official_url("https://arcapi-v4.lowiro.com/latte/28"));
    ARK_CHECK(NetService::is_official_url("https://auth-v2.lowiro.com"));
    ARK_CHECK(!NetService::is_valid_dynamic_url("https://arcapi-v4.lowiro.com/latte/28"));
    ARK_CHECK(!NetService::is_valid_dynamic_url("https://auth-v2.lowiro.com"));
    ARK_CHECK(NetService::is_valid_dynamic_url("https://cdn.r2.community.example/bundles/abc.bin?sig=1"));
    // Dynamic URLs reject private/loopback/CGNAT/link-local/multicast/reserved/IPv4-compat/NAT64 SSRF targets.
    ARK_CHECK(!NetService::is_valid_dynamic_url("http://192.168.10.5:8080/bundle.zip"));
    ARK_CHECK(!NetService::is_valid_dynamic_url("https://127.0.0.1/admin"));
    ARK_CHECK(!NetService::is_valid_dynamic_url("https://169.254.169.254/latest/meta-data/"));
    ARK_CHECK(!NetService::is_valid_dynamic_url("https://10.0.0.1/internal"));
    ARK_CHECK(!NetService::is_valid_dynamic_url("https://172.16.0.1/internal"));
    ARK_CHECK(!NetService::is_valid_dynamic_url("https://100.64.0.1/cgnat"));
    ARK_CHECK(!NetService::is_valid_dynamic_url("https://224.0.0.1/mcast"));
    ARK_CHECK(!NetService::is_valid_dynamic_url("https://240.0.0.1/resv"));
    ARK_CHECK(!NetService::is_valid_dynamic_url("https://sub.localhost/api"));
    ARK_CHECK(!NetService::is_valid_dynamic_url("https://[::127.0.0.1]/api"));
    ARK_CHECK(!NetService::is_valid_dynamic_url("https://[64:ff9b::1]/api"));
    ARK_CHECK(!NetService::is_valid_dynamic_url("https://[fec0::1]/api"));
    ARK_CHECK(!NetService::is_valid_dynamic_url("https://[ff02::1]/api"));
    ARK_CHECK(NetService::is_official_url("https://AUTH.LOWIRO.COM./"));
    ARK_CHECK(OnlineSyncIsolator::is_official_server_url("https://AUTH.LOWIRO.COM./"));
    ARK_CHECK(NetService::is_allowed_redirect("https://cdn.example.org/index", "https://assets.example.org/file"));
    ARK_CHECK(!NetService::is_allowed_redirect("https://cdn.example.org/index", "http://cdn.example.org/file"));
    ARK_CHECK(!NetService::is_allowed_redirect("https://cdn.example.org/index", "https://127.0.0.1/internal"));
    ARK_CHECK(NetService::is_allowed_redirect("http://192.168.10.5:8080/bundle.zip", "http://192.168.10.6/bundle.zip"));
    ARK_CHECK(!NetService::is_valid_dynamic_url("https://arcapi-v3.lowiro.com/bundle.zip"));

    files::ScopedTempDir workspace("ark_net_overhaul_test");
    const auto& tmp = workspace.path();
    std::error_code ec;

    // 2. 7.3.1c auto-adaptation + custom headers + streaming download + SHA-256 verification + ArkNetAPI C-ABI
    {
        MainThreadDispatcher main_thread;
        ModBus bus;
        std::string captured_auth;
        std::string captured_ver;
        size_t captured_download_limit = 0;
        constexpr size_t kExpectedDownloadLimit = 512u << 20;
        static_assert(NetService::download_limit(0) == kExpectedDownloadLimit);
        static_assert(NetService::download_limit(kExpectedDownloadLimit + 1) == kExpectedDownloadLimit + 1);
        static_assert(NetService::download_limit((1u << 30) + 1) == 1u << 30);
        static_assert(NetService::download_limit(1024) == 1024);

        const std::string payload = "ARK_COMMUNITY_BUNDLE_DATA_0123456789";
        const std::string expected_hex = crypto::sha256_hex(payload.data(), payload.size());

        std::atomic<uint32_t> lua_timeout{0};
        NetTransport transport = [&](const std::string& url, const NetRequest& req) -> NetResponse {
            if (url.ends_with("/lua_bundle.bin")) lua_timeout = req.connect_timeout_ms;
            for (const auto& [k, v] : req.headers) {
                if (k == "Authorization") captured_auth = v;
                if (k == "AppVersion") captured_ver = v;
            }
            NetResponse resp{};
            resp.status = 200;
            resp.final_url = url + "?resolved=1";
            resp.headers.emplace_back("X-Served-By", "community-cdn");
            if (url.ends_with("/oversized.bin")) {
                resp.body = payload;
            } else if (!req.download_path.empty()) {
                captured_download_limit = req.max_body_bytes;
                std::error_code dec;
                fs::create_directories(fs::path(req.download_path).parent_path(), dec);
                std::ofstream ofs(req.download_path, std::ios::binary);
                ofs.write(payload.data(), static_cast<std::streamsize>(payload.size()));
                ofs.close();
                if (req.on_progress) {
                    req.on_progress(payload.size() / 2, static_cast<int64_t>(payload.size()));
                    req.on_progress(payload.size(), static_cast<int64_t>(payload.size()));
                }
                resp.downloaded_path = req.download_path;
                resp.bytes_received = payload.size();
                resp.sha256 = expected_hex;
            } else {
                resp.body = R"({"ok":true})";
                resp.bytes_received = resp.body.size();
            }
            return resp;
        };

        NetService net((tmp / "net.cfg").generic_string(), transport, &main_thread);
        net.set_game_version("7.3.1c");
        net.set_allowed_download_roots({tmp.generic_string()});
        ARK_CHECK(net.export_to_mod_bus(bus));

        // Import C-ABI ArkNetAPI v1.0 directly via ModBus
        ArkModApiExport exp{};
        ARK_CHECK(bus.import_native_api(ARK_NET_API_MOD_ID, ARK_NET_API_NAME, ARK_NET_API_VERSION, &exp));
        const auto* api = static_cast<const ArkNetAPI*>(exp.api_table);
        ARK_CHECK(api != nullptr);
        ARK_CHECK(api->api_version == ARK_NET_API_VERSION);
        ARK_CHECK(api->struct_size == sizeof(ArkNetAPI));
        ARK_CHECK(api->is_official_url("https://arcapi-v4.lowiro.com/latte/28"));
        ARK_CHECK(!api->is_official_url("https://community.charts.example/api"));

        // Configure community server via C-ABI (empty from_* -> auto-adapts to 7.3.1c arcapi-v4 + auth-v2!)
        ArkNetCommunityProfile cp{};
        std::snprintf(cp.id, sizeof(cp.id), "%s", "comm.v4");
        std::snprintf(cp.name, sizeof(cp.name), "%s", "Community 7.3.1c");
        std::snprintf(cp.api_origin, sizeof(cp.api_origin), "%s", "http://192.168.1.50:8080/api");
        std::snprintf(cp.auth_origin, sizeof(cp.auth_origin), "%s", "http://192.168.1.50:8080/auth");
        cp.allow_mod_endpoints = 1;
        cp.allow_custom_song_scores = 1;
        char err_buf[256]{};
        ARK_CHECK(api->configure_community_server("native.comm", &cp, true, err_buf, sizeof(err_buf)));
        ARK_CHECK(api->get_mode() == ARK_NET_MODE_COMMUNITY);

        // Verify 7.3.1c arcapi-v4, future versioned hosts, and auth-v2/auth-v3 URLs automatically
        // rewrite to the community server while stripping rotating `/<codename>/<digits>` API suffixes.
        const auto rw_api = net.rewrite_url_if_routed("https://arcapi-v4.lowiro.com/latte/28/score/song");
        ARK_CHECK(rw_api.has_value() && *rw_api == "http://192.168.1.50:8080/api/score/song");
        const auto rw_api_731c = net.rewrite_url_if_routed(
            "https://arcapi-v4.lowiro.com/concentrateavailable/43/game/info");
        ARK_CHECK(rw_api_731c.has_value() && *rw_api_731c == "http://192.168.1.50:8080/api/game/info");
        const auto rw_api_v5 = net.rewrite_url_if_routed(
            "https://arcapi-v5.lowiro.com/futureprefix/99/serve/download/me/song?url=false");
        ARK_CHECK(rw_api_v5.has_value() &&
                  *rw_api_v5 == "http://192.168.1.50:8080/api/serve/download/me/song?url=false");
        const auto rw_api_bare = net.rewrite_url_if_routed("https://arcapi-v4.lowiro.com/score/song");
        ARK_CHECK(rw_api_bare.has_value() && *rw_api_bare == "http://192.168.1.50:8080/api/score/song");
        // Non-rotating REST business routes must NOT be blindly truncated by `/<seg>/<num>` stripping.
        const auto rw_rest_user = net.rewrite_url_if_routed("https://arcapi-v4.lowiro.com/user/123/profile");
        ARK_CHECK(rw_rest_user.has_value() && *rw_rest_user == "http://192.168.1.50:8080/api/user/123/profile");
        const auto rw_rest_pack = net.rewrite_url_if_routed("https://arcapi-v4.lowiro.com/pack/10");
        ARK_CHECK(rw_rest_pack.has_value() && *rw_rest_pack == "http://192.168.1.50:8080/api/pack/10");
        const auto rw_rest_score = net.rewrite_url_if_routed("https://arcapi-v4.lowiro.com/score/42/detail");
        ARK_CHECK(rw_rest_score.has_value() && *rw_rest_score == "http://192.168.1.50:8080/api/score/42/detail");
        const auto rw_auth = net.rewrite_url_if_routed("https://auth-v2.lowiro.com/oauth/token");
        ARK_CHECK(rw_auth.has_value() && *rw_auth == "http://192.168.1.50:8080/auth/oauth/token");
        const auto rw_auth_v3 = net.rewrite_url_if_routed("https://auth-v3.lowiro.com/auth/login");
        ARK_CHECK(rw_auth_v3.has_value() && *rw_auth_v3 == "http://192.168.1.50:8080/auth/auth/login");

        // BindingProfile Schema v3.1 drives exact official origins & prefix (future 8.x+ without Build-ID hardcodes)
        {
            NetService net_prof((tmp / "net_prof.cfg").generic_string(), transport, &main_thread);
            core::BindingProfile prof8;
            prof8.schema_version = 3;
            prof8.game_version = "8.0.0";
            prof8.network_environment = core::BindingNetworkEnvironment{
                "https://arcapi-v5.lowiro.com",
                "https://auth-v3.lowiro.com",
                "/nextgen/55",
                {"future_8x"},
            };
            net_prof.configure_from_binding_profile(prof8);
            CommunityServerProfile comm8;
            comm8.id = "comm.v8";
            comm8.api_origin = "http://127.0.0.1:8081/api";
            comm8.auth_origin = "http://127.0.0.1:8081/auth";
            std::string perr;
            ARK_CHECK(net_prof.configure_community_server("native.comm8", comm8, true, perr));
            const auto rw8_match = net_prof.rewrite_url_if_routed(
                "https://arcapi-v5.lowiro.com/nextgen/55/score/song");
            ARK_CHECK(rw8_match.has_value() && *rw8_match == "http://127.0.0.1:8081/api/score/song");
            const auto rw8_other = net_prof.rewrite_url_if_routed(
                "https://arcapi-v5.lowiro.com/customword/77/score/song");
            ARK_CHECK(rw8_other.has_value() && *rw8_other == "http://127.0.0.1:8081/api/customword/77/score/song");
            const auto rw8_user = net_prof.rewrite_url_if_routed(
                "https://arcapi-v5.lowiro.com/user/123/profile");
            ARK_CHECK(rw8_user.has_value() && *rw8_user == "http://127.0.0.1:8081/api/user/123/profile");
            const auto rw8_auth = net_prof.rewrite_url_if_routed("https://auth-v3.lowiro.com/oauth/token");
            ARK_CHECK(rw8_auth.has_value() && *rw8_auth == "http://127.0.0.1:8081/auth/oauth/token");

            // set_game_version("8.0.0") without profile metadata must stay on V4/V2, never regress to 6.x
            NetService net_v8((tmp / "net_v8.cfg").generic_string(), transport, &main_thread);
            net_v8.set_game_version("8.0.0");
            ARK_CHECK(net_v8.configure_community_server("native.v8", comm8, true, perr));
            const auto prof_snap = net_v8.community_server_profile();
            ARK_CHECK(prof_snap.has_value() &&
                      prof_snap->from_api_origin == CommunityServerProfile::kDefaultOfficialApiOriginV4 &&
                      prof_snap->from_auth_origin == CommunityServerProfile::kDefaultOfficialAuthOriginV2);
        }

        ArkNetServerInfo sinfo{};
        ARK_CHECK(api->get_server_info(&sinfo));
        ARK_CHECK(sinfo.mode == ARK_NET_MODE_COMMUNITY && sinfo.is_official == 0 && sinfo.has_community_profile == 1);

        // Register custom backend route via C-ABI
        ARK_CHECK(api->register_backend_route(
            "native.comm", "https://cdn-origin.lowiro.com", "https://cdn.community.example", err_buf, sizeof(err_buf)));

        // Submit C-ABI dynamic URL request with custom headers + streaming disk download + progress + SHA-256
        struct CbState {
            std::atomic<bool> done{false};
            int32_t status = 0;
            uint64_t last_rx = 0;
            int progress_calls = 0;
            std::string downloaded;
            std::string sha;
            std::string served_by;
        } state;

        const fs::path dl_path = tmp / "bundle_ok.bin";
        const std::string dl_str = dl_path.generic_string();
        ArkNetHeader hdrs[2] = {
            {"Authorization", "Bearer test-token-123"},
            {"AppVersion", "7.3.1c"},
        };
        ArkNetRequestSpec spec{};
        spec.url = "https://cdn.community.example/packs/pack01.bin";
        spec.method = "GET";
        spec.headers = hdrs;
        spec.header_count = 2;
        spec.follow_redirects = 1;
        spec.max_redirects = 5;
        spec.download_path = dl_str.c_str();
        spec.expected_sha256 = expected_hex.c_str();

        const uint64_t req_id = api->request(
            "native.comm", &spec,
            [](const ArkNetResponseView* r, void* ud) {
                auto* st = static_cast<CbState*>(ud);
                st->status = r->status;
                if (r->downloaded_path) st->downloaded = r->downloaded_path;
                if (r->sha256) st->sha = r->sha256;
                for (uint32_t i = 0; i < r->header_count; ++i) {
                    if (std::string_view(r->headers[i].name) == "X-Served-By") {
                        st->served_by = r->headers[i].value;
                    }
                }
                st->done.store(true);
            },
            [](uint64_t, uint64_t rx, int64_t, void* ud) {
                auto* st = static_cast<CbState*>(ud);
                st->last_rx = rx;
                ++st->progress_calls;
            },
            &state, err_buf, sizeof(err_buf));
        ARK_CHECK(req_id != 0);

        for (int i = 0; i < 200 && !state.done.load(); ++i) {
            main_thread.drain();
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        ARK_CHECK(state.done.load());
        ARK_CHECK(state.status == 200);
        ARK_CHECK(captured_auth == "Bearer test-token-123");
        ARK_CHECK(captured_ver == "7.3.1c");
        ARK_CHECK(captured_download_limit == kExpectedDownloadLimit);
        ARK_CHECK(state.served_by == "community-cdn");
        ARK_CHECK(state.downloaded == dl_str);
        ARK_CHECK(state.sha == expected_hex);
        ARK_CHECK(state.progress_calls >= 1 && state.last_rx == payload.size());
        ARK_CHECK(fs::is_regular_file(dl_path, ec));

        const auto oversized_path = tmp / "oversized.bin";
        NetRequest oversized_req{};
        oversized_req.url = "https://cdn.community.example/oversized.bin";
        oversized_req.download_path = oversized_path.generic_string();
        oversized_req.max_body_bytes = payload.size() - 1;
        std::optional<NetResponse> oversized_resp;
        std::string oversized_error;
        ARK_CHECK(net.submit("native.comm", std::move(oversized_req), oversized_error,
                             [&](uint64_t, const NetResponse& response) { oversized_resp = response; }) != 0);
        for (int i = 0; i < 200 && !oversized_resp; ++i) {
            main_thread.drain();
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        ARK_CHECK(oversized_resp);
        ARK_CHECK(oversized_resp->error == "HTTP download exceeds size limit");
        ARK_CHECK(oversized_resp->downloaded_path.empty() && !fs::exists(oversized_path));

        // Verify SHA-256 mismatch rejects download fail-closed
        const fs::path bad_dl = tmp / "bundle_bad.bin";
        const std::string bad_dl_str = bad_dl.generic_string();
        std::atomic<bool> bad_done{false};
        std::string bad_err;
        NetRequest bad_req{};
        bad_req.url = "https://cdn.community.example/packs/corrupt.bin";
        bad_req.download_path = bad_dl_str;
        bad_req.expected_sha256 = "0000000000000000000000000000000000000000000000000000000000000000";
        std::string sub_err;
        ARK_CHECK(net.submit(
            "native.comm", bad_req, sub_err,
            [&](uint64_t, const NetResponse& r) {
                bad_err = r.error;
                bad_done.store(true);
            }) != 0);
        for (int i = 0; i < 200 && !bad_done.load(); ++i) {
            main_thread.drain();
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        ARK_CHECK(bad_done.load() && bad_err.find("SHA-256") != std::string::npos);

        // Verify Lua ark.net.request / ark.net.download / ark.net.server_info integration
        ark::tests::TestLuaBindings sb{};
        sb.net = &net;
        ark::tests::TestLuaHost lua(sb);
        lua.set_mod_capabilities("lua.comm", ARK_CAP_NET_ROUTE | ARK_CAP_COMMUNITY_SERVER);
        const std::string lua_dl = (tmp / "lua_dl.bin").generic_string();
        std::string lua_err;
        ARK_CHECK(lua.execute_script("lua.comm", 0,
            "local si = ark.net.server_info()\n"
            "assert(si.is_official == false and si.mode == 'community')\n"
            "_G.dl_ok = false\n"
            "local id, err = ark.net.download({\n"
            "  url = 'https://cdn.community.example/lua_bundle.bin',\n"
            "  connect_timeout_ms = 4294967297,\n"
            "  download_path = '" + lua_dl + "',\n"
            "  headers = { Authorization = 'Bearer lua-tok' }\n"
            "}, function(resp) _G.dl_ok = (resp.status == 200 and resp.bytes_received > 0) end,\n"
            "   function(rx, tot) _G.dl_rx = rx end)\n"
            "assert(id ~= nil, tostring(err))\n",
            &lua_err));
        for (int i = 0; i < 200; ++i) {
            main_thread.drain();
            auto r = lua.eval_repl("lua.comm", "tostring(dl_ok)");
            if (r.ok && r.result == "true") break;
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        auto dl_res = lua.eval_repl("lua.comm", "tostring(dl_ok) .. ':' .. tostring(dl_rx)");
        ARK_CHECK(dl_res.ok && dl_res.result == ("true:" + std::to_string(payload.size())));
        ARK_CHECK(lua_timeout == NetRequest{}.connect_timeout_ms); // Out-of-range input must not wrap to 1 ms.

        api->unregister_mod("native.comm");
        net.unexport_from_mod_bus();
    }

}

void test_net_parallel_transfers_and_credentials() {
    using namespace ark::runtime;
    using namespace std::chrono_literals;
    files::ScopedTempDir workspace("ark_net_batch");
    const auto root = workspace.path();
    std::atomic<int> active{0};
    std::atomic<int> attempts{0};
    std::promise<void> release;
    auto ready = release.get_future().share();
    std::map<std::string, std::string> secrets;
    NetService net("", [&](const std::string& url, const NetRequest& req) -> NetResponse {
        NetResponse out{200, "data", {}};
        if (url.ends_with("/batch")) {
            req.on_progress(2, 4);
            ++active;
            if (ready.wait_for(8s) != std::future_status::ready) return {0, {}, "worker timeout"};
        } else if (url.ends_with("/retry")) {
            if (++attempts == 1) return {503, {}, {}};
            out.headers = {{"Set-Cookie", "a=b"}, {"set-cookie", "c=d"}};
        } else if (url.ends_with("/short")) {
            out.headers = {{"Content-Length", "9"}};
        } else if (url.ends_with("/partial")) {
            out.status = 206;
        }
        return out;
    }, nullptr, [&](const std::string& key, const std::string& op, const std::string& value) -> NetResponse {
        if (op == "load") return secrets.contains(key) ? NetResponse{200, secrets[key], {}} : NetResponse{404, {}, {}};
        if (op == "clear") secrets.erase(key);
        else secrets[key] = value;
        return {204, {}, {}};
    });
    net.set_allowed_download_roots({root.string()});
    std::string error;
    auto poll = [&](uint64_t id, const char* owner = "charts.mod") -> NetResponse {
        if (!id) return {0, {}, "submit_failed"};
        const auto until = std::chrono::steady_clock::now() + 5s;
        do {
            if (auto r = net.take_response(owner, id, error)) return *r;
            if (error != "pending") return {0, {}, error};
            std::this_thread::sleep_for(2ms);
        } while (std::chrono::steady_clock::now() < until);
        return {0, {}, "timeout"};
    };
    NetRequest req;
    req.url = "https://cdn.example.org/batch";
    req.expected_bytes = 4;
    std::vector<uint64_t> ids;
    for (int n = 0; n < 17; ++n) {
        req.download_path = (root / (std::to_string(n) + ".bin")).string();
        ids.push_back(net.submit("charts.mod", req, error));
        ARK_CHECK(ids.back() != 0);
    }
    const auto timeout = std::chrono::steady_clock::now() + 5s;
    while (active < 17 && std::chrono::steady_clock::now() < timeout) std::this_thread::sleep_for(2ms);
    ARK_CHECK(active == 17);
    ARK_CHECK(!net.submit("charts.mod", req, error) && error == "download_destination_busy");
    ARK_CHECK(!net.progress("other.mod", ids.front(), error));
    auto progress = net.progress("charts.mod", ids.front(), error);
    ARK_CHECK(progress && progress->state == "running" && progress->fraction == 0.5 && progress->attempt == 1);
    ARK_CHECK(net.cancel_request("charts.mod", ids.back()));
    ids.pop_back();
    release.set_value();
    for (const auto id : ids) {
        const auto r = poll(id);
        ARK_CHECK(r.error.empty() && r.status == 200 && files::read_text_file(r.downloaded_path) == "data");
        ARK_CHECK(!net.progress("charts.mod", id, error));
    }
    ARK_CHECK(!fs::exists(req.download_path));
    req.url = "https://cdn.example.org/retry";
    req.download_path = (root / "retry.bin").string();
    req.max_retries = 1;
    const auto retried = poll(net.submit("charts.mod", req, error));
    ARK_CHECK(retried.status == 200 && retried.attempts == 2 && attempts == 2);
    ARK_CHECK(retried.set_cookies.size() == 2 && retried.set_cookies[1] == "c=d");
    req.method = "POST";
    ARK_CHECK(!net.submit("charts.mod", req, error));
    req.method = "GET";
    req.max_retries = 0;
    std::ofstream(req.download_path) << "previous";
    for (const auto* suffix : {"short", "partial", "mismatch"}) {
        req.url = std::string("https://cdn.example.org/") + suffix;
        req.expected_bytes = req.url.ends_with("mismatch") ? 10u : 0u;
        ARK_CHECK(!poll(net.submit("charts.mod", req, error)).error.empty());
        ARK_CHECK(files::read_text_file(req.download_path) == "previous");
    }
    ARK_CHECK(NetService::is_valid_dynamic_url("https://cdn.example.org/chart?sig=" + std::string(6100, 'a')));
    const auto before = net.diagnostics("charts.mod").size();
    ARK_CHECK(net.set_network_mode(ARK_NET_MODE_OFFLINE, error));
    const std::string origin = "https://charts.example.org";
    const std::string secret("a\0b", 3);
    ARK_CHECK(!net.credential("charts.mod", {"save", "http://localhost", "login", secret}, error));
    const auto saved = net.credential("charts.mod", {"save", origin, "login", secret}, error);
    const auto loaded = net.credential("charts.mod", {"load", origin + ":443/", "login", {}}, error);
    const auto other = net.credential("other.mod", {"load", origin, "login", {}}, error);
    const auto different = net.credential("charts.mod", {"load", origin, "alt", {}}, error);
    const auto cleared = net.credential("charts.mod", {"clear", origin, "login", {}}, error);
    ARK_CHECK(!net.take_response("other.mod", loaded, error));
    ARK_CHECK(!net.progress("charts.mod", loaded, error));
    ARK_CHECK(poll(saved).status == 204 && poll(loaded).body == secret);
    ARK_CHECK(poll(other, "other.mod").status == 404 && poll(different).status == 404);
    ARK_CHECK(poll(cleared).status == 204);
    ARK_CHECK(poll(net.credential("charts.mod", {"load", origin, "login", {}}, error)).status == 404);
    ARK_CHECK(net.diagnostics("charts.mod").size() == before);
}

void test_net_lua_session_and_download_batch() {
    using namespace ark::runtime;
    files::ScopedTempDir tmp("ark_net_session");
    MainThreadDispatcher main;
    std::string record;
    NetService net("", [](const std::string& url, const NetRequest& request) -> NetResponse {
        NetResponse response{200, "abcd", {}};
        if (url.ends_with("/login")) {
            response.status = 302;
            response.headers = {{"Set-Cookie", "temporary=t; Path=/"},
                                {"Set-Cookie", "sid=s; Path=/v1; Max-Age=300; Secure"},
                                {"Set-Cookie", "bad=b; Domain=unrelated.org; Path=/"},
                                {"Set-Cookie", "old=o; Expires=Thu, 01 Jan 1970 00:00:00 GMT, current=c; Path=/"}};
        } else if (url.ends_with("/v1/user") || url.ends_with("/v100")) {
            std::string auth, cookie;
            for (const auto& [k,v] : request.headers) {
                if (k == "Cookie") cookie = v;
                if (k == "Authorization") auth = v;
            }
            response.body = auth + "|" + cookie;
            if (url.ends_with("/v1/user")) response.headers = {{"Set-Cookie", "sid=removed; Path=/v1; Max-Age=0"}};
        }
        return response;
    }, &main, [&](const std::string&, const std::string& op, const std::string& value) -> NetResponse {
        if (op == "load") return {record.empty() ? 404 : 200, record, {}};
        record = value;
        return {204, {}, {}};
    });
    net.set_allowed_download_roots({tmp.path().generic_string()});
    TestLuaBindings sb{};
    sb.net = &net;
    TestLuaHost lua(sb);
    lua.set_mod_capabilities("lua.charts", ARK_CAP_NET_ROUTE);
    std::string err;
    const std::string script = R"LUA(
        local sessions = require("ark_stdlib.net_session")
        local downloads = require("ark_stdlib.downloads")
        local site = "https://charts.example.org"
        assert(not sessions.new("http://charts.example.org"))
        local s = assert(sessions.new(site, "account"))
        assert(not s:request({path="//other.example.org"}, function() end))
        local now = ark.net.unix_time()
        assert(s:set_tokens("expired", "refresh", now-1))
        assert(not s:status().has_token and s:status().has_refresh)
        assert(s:set_tokens("tok", "refresh", now+300))
        local opts = {path="/login", method="POST", body="{}"}
        assert(s:request(opts, function(r)
            assert(r.status == 302 and s:status().cookie_count == 3)
            assert(s:save(function(ok)
                assert(ok)
                local restored = assert(sessions.new(site, "account"))
                assert(restored:restore(function(found)
                    assert(found and restored:status().cookie_count == 1)
                    local access, refresh = restored:tokens()
                    assert(access == "tok" and refresh == "refresh")
                    assert(restored:request({path="/v100"}, function(user)
                        assert(user.body == "Bearer tok|")
                        assert(restored:request({path="/v1/user"}, function(user2)
                            assert(user2.body == "Bearer tok|sid=s" and restored:status().cookie_count == 0)
                            assert(restored:request({path="/login"}, function(late)
                                assert(late.error == "session_changed")
                                _G.late_done = true
                            end))
                            assert(restored:clear(function(cleared)
                                assert(cleared)
                                assert(restored:restore(function(loaded, reason)
                                    assert(not loaded and reason == "not_found")
                                    _G.login_done = true
                                end))
                            end))
                        end))
                    end))
                end))
            end))
        end))
        assert(not opts.headers and not opts.url)
        local dir = [==[)LUA" + tmp.path().generic_string() + R"LUA(]==]
        local specs = {}
        for n = 1, 7 do
            specs[n] = {url=site.."/asset", download_path=dir.."/asset"..n, expected_bytes=4}
        end
        local batch = assert(downloads.batch(specs, 5))
        local p = batch:update()
        assert(p.running == 5 and p.queued == 2 and p.total_bytes == 28)
        assert(batch:cancel(7) == 1)
        _G.tick_batch = function()
            local state = batch:update()
            return state.done and state.cancelled == 1 and state.completed == 6 and state.failed == 0
                and state.bytes_received == 24 and not state.ok
        end
    )LUA";
    ARK_CHECK(lua.execute_script("lua.charts", 0, script, &err));
    for (int i = 0; i < 500; ++i) {
        main.drain();
        auto r = lua.eval_repl("lua.charts", "tostring(tick_batch() and login_done and late_done)");
        if (r.ok && r.result == "true") return;
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    ARK_CHECK(false);
}

void test_net_p0b2_ssrf_download_hardening_and_server_observe() {
    using namespace ark::runtime;
    namespace fs = std::filesystem;
    files::ScopedTempDir tmp("ark_net_p0b2");
    MainThreadDispatcher main;
    main.bind_current_thread_as_main();

    std::string cred_record;
    NetService net(
        "",
        [](const std::string& url, const NetRequest& r) -> NetResponse {
            if (url.ends_with("/redirect")) {
                NetResponse resp{};
                resp.status = 200;
                resp.body = "secret-metadata";
                resp.bytes_received = resp.body.size();
                resp.final_url = "http://169.254.169.254/latest/meta-data/";
                return resp;
            }
            if (url.ends_with("/payload.bin")) {
                NetResponse resp{};
                resp.status = 200;
                resp.final_url = url;
                resp.body = std::string("\x7f" "ELF\x02\x01\x01\x00", 8);
                resp.bytes_received = resp.body.size();
                if (!r.download_path.empty()) {
                    std::ofstream ofs(r.download_path, std::ios::binary);
                    ofs.write(resp.body.data(), static_cast<std::streamsize>(resp.body.size()));
                    resp.downloaded_path = r.download_path;
                    resp.body.clear();
                }
                return resp;
            }
            NetResponse resp{};
            resp.status = 200;
            resp.body = "ok";
            resp.bytes_received = 2;
            resp.final_url = url;
            return resp;
        },
        &main,
        [&](const std::string&, const std::string& op, const std::string& value) -> NetResponse {
            if (op == "load") return {cred_record.empty() ? 404 : 200, cred_record, {}};
            cred_record = value;
            return {204, {}, {}};
        });

    // 1. Fail-closed when allowed_download_roots is empty.
    std::string err;
    {
        NetRequest req{};
        req.url = "https://cdn.example.org/data.bin";
        req.download_path = (tmp / "no_root.bin").generic_string();
        ARK_CHECK(net.submit("mod.a", req, err, [](uint64_t, const NetResponse&) {}) == 0);
        ARK_CHECK(!err.empty());
    }

    net.set_allowed_download_roots({tmp.path().generic_string()});

    // 2. Executable extensions rejected before transfer.
    {
        NetRequest req{};
        req.url = "https://cdn.example.org/libevil.so";
        req.download_path = (tmp / "libevil.so").generic_string();
        err.clear();
        ARK_CHECK(net.submit("mod.a", req, err, [](uint64_t, const NetResponse&) {}) == 0);
        ARK_CHECK(!err.empty());
    }

    // 3. Expanded SSRF dynamic URL targets rejected.
    for (const char* ssrf_url : {
             "http://127.0.0.1/admin",
             "http://169.254.169.254/latest/meta-data/",
             "http://10.0.0.1/internal",
             "http://172.16.0.1/internal",
             "http://192.168.1.1/router",
             "http://100.64.0.1/cgnat",
             "http://sub.localhost:8080/",
             "http://[::127.0.0.1]/",
             "http://[64:ff9b::1]/",
             "http://[fec0::1]/",
             "http://[ff02::1]/",
         }) {
        NetRequest req{};
        req.url = ssrf_url;
        err.clear();
        ARK_CHECK(net.submit("mod.a", req, err, [](uint64_t, const NetResponse&) {}) == 0);
    }

    // 4. Redirect to private/SSRF final_url rejected post-transfer.
    {
        NetRequest req{};
        req.url = "https://cdn.example.org/redirect";
        std::optional<NetResponse> got;
        ARK_CHECK(net.submit("mod.a", req, err, [&](uint64_t, const NetResponse& resp) { got = resp; }) != 0);
        for (int i = 0; i < 200 && !got; ++i) {
            main.drain();
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        ARK_CHECK(got.has_value());
        ARK_CHECK(!got->error.empty() && got->body.empty());
    }

    // 5. ELF magic bytes rejected when downloading to .bin path.
    {
        const fs::path dst = tmp / "payload.bin";
        NetRequest req{};
        req.url = "https://cdn.example.org/payload.bin";
        req.download_path = dst.generic_string();
        std::optional<NetResponse> got;
        ARK_CHECK(net.submit("mod.a", req, err, [&](uint64_t, const NetResponse& resp) { got = resp; }) != 0);
        for (int i = 0; i < 200 && !got; ++i) {
            main.drain();
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        ARK_CHECK(got.has_value() && !got->error.empty());
        ARK_CHECK(!fs::exists(dst));
    }

    // 6. Non-API third-party URLs never passively flip OFFICIAL -> COMMUNITY.
    net.set_sandbox_mode(ARK_SANDBOX_OFFLINE);
    net.observe_connected_server_url("https://cdn.unrelated.example/image.png");
    ARK_CHECK(net.server_info().is_official);

    // 7. Uppercase HTTPS:// origin is accepted by credential().
    {
        std::optional<NetResponse> got;
        const uint64_t cid = net.credential(
            "mod.a", {"save", "HTTPS://auth.example.org", "tok", "secret-val"}, err,
            [&](uint64_t, const NetResponse& resp) { got = resp; });
        ARK_CHECK(cid != 0);
        for (int i = 0; i < 200 && !got; ++i) {
            main.drain();
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        ARK_CHECK(got.has_value() && got->status == 204);
    }
}

ARK_REGISTER_TEST(runtime_contracts, test_net_p0b2_ssrf_download_hardening_and_server_observe);
ARK_REGISTER_TEST(runtime_contracts, test_net_lua_session_and_download_batch);
ARK_REGISTER_TEST(runtime_contracts, test_net_parallel_transfers_and_credentials);
ARK_REGISTER_TEST(runtime_contracts, test_community_net_transport_and_isolator);
ARK_REGISTER_TEST(runtime_contracts, test_community_net_lua_policy_and_lock);
ARK_REGISTER_TEST(runtime_contracts, test_network_sdk_overhaul_and_c_abi_ark_net);

} // namespace ark::tests
