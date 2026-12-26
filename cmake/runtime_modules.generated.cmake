# =============================================================================
# AUTO-GENERATED FROM runtime/**/module.yaml — DO NOT EDIT BY HAND
# Regenerate via: python tools/gen_module_topology.py
# =============================================================================

function(ark_define_infra_libraries)
    ark_add_runtime_library(
        ID data
        CMAKE_TARGET ark_data
        LAYER INFRA
        INCLUDES runtime/data/include
        SOURCES
            runtime/data/amod_package.cpp
            runtime/data/atomic_document_store.cpp
            runtime/data/package_repackager.cpp
            runtime/data/private_native_dcl.cpp
            runtime/data/zip_archive.cpp
        PUBLIC_LINKS ark_fabric
        EXTRA_LINKS ark_miniz
        COMPILE_DEFINITIONS ARK_HAS_MINIZ=1
    )

    ark_add_runtime_library(
        ID host_base
        CMAKE_TARGET ark_host_base
        LAYER INFRA
        INCLUDES runtime/host/base/include
        SOURCES
            runtime/host/c_abi_event_projection.cpp
            runtime/host/main_thread_dispatcher.cpp
            runtime/host/async_request.cpp
            runtime/host/module_registry.cpp
            runtime/host/capability_snapshot.cpp
            runtime/host/registry_port.cpp
        PUBLIC_LINKS ark_loader
        POSIX_THREADS_PUBLIC
    )

    ark_add_runtime_library(
        ID safety
        CMAKE_TARGET ark_safety
        LAYER INFRA
        INCLUDES runtime/safety_service/include
        SOURCES
            runtime/safety_service/crash_guard.cpp
        DEPENDS data
        PUBLIC_LINKS ark_fabric
    )

    ark_add_runtime_library(
        ID script_host
        CMAKE_TARGET ark_script_host
        LAYER INFRA
        INCLUDES runtime/script_host/include
        PRIVATE_GENERATED_INCLUDE
        SOURCES
            runtime/script_host/lua_vm_core.cpp
            runtime/script_host/lua_sandbox_env.cpp
            runtime/script_host/lua_event_dispatcher.cpp
            runtime/script_host/lua_scene_registry.cpp
            runtime/script_host/lua_debug_session.cpp
            runtime/script_host/lua_script_host.cpp
            runtime/script_host/lua_json_codec.cpp
            runtime/script_host/native_lua_bridge.cpp
            runtime/script_host/bindings/lua_bind_root.cpp
            runtime/script_host/bindings/lua_bind_json.cpp
        GENERATED_SOURCES ARK_LUA_STDLIB_BUNDLE_CPP
        CODEGEN_DEPENDENCIES ark_lua_stdlib_bundle
        PUBLIC_DEPENDS host_base
        PUBLIC_LINKS lua54
    )

    ark_add_runtime_library(
        ID wasm_host
        CMAKE_TARGET ark_wasm_host
        LAYER INFRA
        INCLUDES runtime/wasm_host/include
        SOURCES
            runtime/wasm_host/wasm_host_service.cpp
            runtime/wasm_host/wasm_module.cpp
            runtime/wasm_host/wasm_import_context.cpp
        DEPENDS host_base
        EXTRA_LINKS ark_wamr
    )

    ark_add_runtime_library(
        ID mod_discovery
        CMAKE_TARGET ark_mod_discovery
        LAYER INFRA
        INCLUDES runtime/mod_discovery/include
        PRIVATE_INCLUDES runtime/mod_discovery/private/include
        SOURCES
            runtime/mod_discovery/mod_scanner.cpp
            runtime/mod_discovery/hot_reload_manager.cpp
            runtime/mod_discovery/mod_activation.cpp
            runtime/mod_discovery/reload_plan.cpp
            runtime/mod_discovery/install_transaction_engine.cpp
            runtime/mod_discovery/package_import.cpp
            runtime/mod_discovery/full_backup.cpp
            runtime/mod_discovery/mod_trust_verifier.cpp
            runtime/mod_discovery/system_bundle_provisioner.cpp
        PUBLIC_DEPENDS host_base safety
        DEPENDS data wasm_host
    )
endfunction()

function(ark_define_kernel_modules)
    ark_add_runtime_module(
        ID c_abi_bridge
        KIND KERNEL
        INCLUDES runtime/c_abi_bridge/include
        SOURCES
            runtime/c_abi_bridge/c_abi_bridge_module.cpp
        EXTRA_LINKS ark_arcaea_bindings
    )

    ark_add_runtime_module(
        ID director_tick
        KIND KERNEL
        INCLUDES runtime/lifecycle/director_tick/include
        SOURCES
            runtime/lifecycle/director_tick_service.cpp
            runtime/lifecycle/director_tick_module.cpp
        EXTRA_LINKS ark_arcaea_bindings
    )

    ark_add_runtime_module(
        ID ipc
        KIND KERNEL
        INCLUDES runtime/ipc_service/include
        SOURCES
            runtime/ipc_service/ipc_bridge_service.cpp
            runtime/ipc_service/ipc_jsonrpc.cpp
            runtime/ipc_service/ipc_module.cpp
    )

    ark_add_runtime_module(
        ID isolation
        KIND KERNEL
        INCLUDES runtime/sandbox_service/include
        SOURCES
            runtime/sandbox_service/online_sync_isolator.cpp
            runtime/sandbox_service/isolation_module.cpp
        PUBLIC_LINKS ark_arcaea_bindings
        EXTRA_LINKS ark_data
    )

    ark_add_runtime_module(
        ID lifecycle_hooks
        KIND KERNEL
        INCLUDES runtime/lifecycle/lifecycle_hooks/include
        SOURCES
            runtime/lifecycle/lifecycle_hook_service.cpp
            runtime/lifecycle/lifecycle_hooks_module.cpp
        EXTRA_LINKS ark_arcaea_bindings
    )

    ark_add_runtime_module(
        ID note_pipeline
        KIND KERNEL
        INCLUDES runtime/note_pipeline/include
        SOURCES
            runtime/note_pipeline/note_pipeline_service.cpp
            runtime/note_pipeline/note_group_render_service.cpp
            runtime/note_pipeline/note_pipeline_module.cpp
        DEPENDS isolation
        PUBLIC_LINKS ark_arcaea_bindings
    )

    ark_add_runtime_module(
        ID platform_bridge
        KIND KERNEL
        INCLUDES runtime/platform_bridge/include
        SOURCES
            runtime/platform_bridge/platform_bridge_service.cpp
            runtime/platform_bridge/platform_asset_store.cpp
            runtime/platform_bridge/platform_system_ui.cpp
            runtime/platform_bridge/platform_lifecycle_adapter.cpp
            runtime/platform_bridge/platform_background_tasks.cpp
            runtime/platform_bridge/platform_store_watcher.cpp
            runtime/platform_bridge/platform_bridge_module.cpp
        EXTRA_LINKS ark_data
    )

    ark_add_runtime_module(
        ID registry
        KIND KERNEL
        INCLUDES
            runtime/registry_service/include
            runtime/hook_service/include
        SOURCES
            runtime/registry_service/registry_service.cpp
            runtime/registry_service/registry_module.cpp
            runtime/hook_service/hook_arbitration_service.cpp
    )

    ark_add_runtime_module(
        ID storage
        KIND KERNEL
        INCLUDES
            runtime/storage_service/include
            runtime/history_service/include
        SOURCES
            runtime/storage_service/mod_storage_service.cpp
            runtime/storage_service/settings_registry.cpp
            runtime/storage_service/storage_module.cpp
            runtime/history_service/history_service.cpp
        DEPENDS isolation
        EXTRA_LINKS ark_data ark_arcaea_bindings
    )

    ark_add_runtime_module(
        ID net
        KIND KERNEL
        INCLUDES runtime/net_service/include
        SOURCES
            runtime/net_service/net_service.cpp
            runtime/net_service/net_routing_policy.cpp
            runtime/net_service/net_http_execution.cpp
            runtime/net_service/net_module.cpp
        DEPENDS isolation storage
        PUBLIC_LINKS ark_arcaea_bindings
        EXTRA_LINKS ark_data
    )
    if (WIN32)
        target_link_libraries(ark_mod_net PUBLIC ws2_32)
    endif()

    ark_add_runtime_module(
        ID telemetry
        KIND KERNEL
        INCLUDES runtime/gameplay_service/telemetry/include
        SOURCES
            runtime/gameplay_service/gameplay_telemetry.cpp
            runtime/gameplay_service/telemetry_module.cpp
        PUBLIC_LINKS ark_arcaea_bindings
    )

    ark_add_runtime_module(
        ID ui_bridge
        KIND KERNEL
        INCLUDES runtime/ui_service/ui_bridge/include
        SOURCES
            runtime/ui_service/cocos_bridge.cpp
            runtime/ui_service/cocos_bridge_nodes.cpp
            runtime/ui_service/cocos_bridge_widgets.cpp
            runtime/ui_service/cocos_node_ops.cpp
            runtime/ui_service/layout_engine.cpp
            runtime/ui_service/ui_tree_service.cpp
            runtime/ui_service/ui_tree_query.cpp
            runtime/ui_service/ui_tree_inspector.cpp
            runtime/ui_service/node_fields_store.cpp
            runtime/ui_service/tween_engine.cpp
            runtime/ui_service/ui_bridge_module.cpp
        PUBLIC_LINKS ark_arcaea_bindings
    )

    ark_add_runtime_module(
        ID audio
        KIND KERNEL
        INCLUDES runtime/audio_service/include
        SOURCES
            runtime/audio_service/fmod_audio_service.cpp
            runtime/audio_service/audio_playback_control.cpp
            runtime/audio_service/audio_waveform.cpp
            runtime/audio_service/audio_overrides.cpp
            runtime/audio_service/audio_c_abi.cpp
            runtime/audio_service/audio_module.cpp
        DEPENDS isolation ui_bridge
        PUBLIC_LINKS ark_arcaea_bindings
    )

    ark_add_runtime_module(
        ID scene_lifecycle
        KIND KERNEL
        INCLUDES runtime/ui_service/scene_lifecycle/include
        SOURCES
            runtime/ui_service/scene_c_abi.cpp
            runtime/ui_service/scene_lifecycle_service.cpp
            runtime/ui_service/scene_factory_overlay.cpp
            runtime/ui_service/scene_transition_router.cpp
            runtime/ui_service/scene_lifecycle_module.cpp
        PUBLIC_DEPENDS ui_bridge
        PUBLIC_LINKS ark_arcaea_bindings
    )

    ark_add_runtime_module(
        ID touch
        KIND KERNEL
        INCLUDES runtime/ui_service/touch/include
        SOURCES
            runtime/ui_service/touch_router_service.cpp
            runtime/ui_service/touch_module.cpp
        PUBLIC_DEPENDS platform_bridge ui_bridge
        PUBLIC_LINKS ark_arcaea_bindings
    )

    ark_add_runtime_module(
        ID vfs
        KIND KERNEL
        INCLUDES runtime/vfs_service/include
        SOURCES
            runtime/vfs_service/vfs_hook_service.cpp
            runtime/vfs_service/vfs_module.cpp
        EXTRA_LINKS ark_arcaea_bindings
    )

    ark_add_runtime_module(
        ID catalog
        KIND KERNEL
        INCLUDES runtime/chart_service/catalog/include
        SOURCES
            runtime/chart_service/aff_document.cpp
            runtime/chart_service/aff_carrier_lowering.cpp
            runtime/chart_service/catalog_service.cpp
            runtime/chart_service/custom_chart_service.cpp
            runtime/chart_service/parser_extension_service.cpp
            runtime/chart_service/parser_extension_pipeline.cpp
            runtime/chart_service/parser_extension_objects.cpp
            runtime/chart_service/parser_extension_consumers.cpp
            runtime/chart_service/catalog_module.cpp
        PUBLIC_DEPENDS note_pipeline storage
        DEPENDS isolation vfs
        PUBLIC_LINKS ark_arcaea_bindings ark_data
    )

    ark_add_runtime_module(
        ID chart_pipeline
        KIND KERNEL
        INCLUDES runtime/chart_pipeline/include
        SOURCES
            runtime/chart_pipeline/chart_compilation_service.cpp
            runtime/chart_pipeline/chart_compilation_hooks.cpp
            runtime/chart_pipeline/chart_compilation_stages.cpp
            runtime/chart_pipeline/chart_sky_geometry.cpp
            runtime/chart_pipeline/chart_pipeline_module.cpp
        PUBLIC_DEPENDS catalog isolation
        DEPENDS note_pipeline
        PUBLIC_LINKS ark_arcaea_bindings
    )

    ark_add_runtime_module(
        ID live_catalog
        KIND KERNEL
        INCLUDES runtime/chart_service/live_catalog/include
        SOURCES
            runtime/chart_service/live_catalog_hooks.cpp
            runtime/chart_service/live_catalog_json.cpp
            runtime/chart_service/live_catalog_service.cpp
            runtime/chart_service/live_catalog_assets.cpp
            runtime/chart_service/live_catalog_packs.cpp
            runtime/chart_service/live_catalog_songs.cpp
            runtime/chart_service/live_catalog_publish.cpp
            runtime/chart_service/live_catalog_transactions.cpp
            runtime/chart_service/live_catalog_module.cpp
        PUBLIC_DEPENDS catalog
        DEPENDS isolation scene_lifecycle platform_bridge
        PUBLIC_LINKS ark_arcaea_bindings
        EXTRA_LINKS ark_data
    )

    ark_add_runtime_module(
        ID timing
        KIND KERNEL
        INCLUDES runtime/gameplay_service/timing/include
        SOURCES
            runtime/gameplay_service/audio_clock_sync.cpp
            runtime/gameplay_service/gameplay_timing_service.cpp
            runtime/gameplay_service/playback_plan_coordinator.cpp
            runtime/gameplay_service/timing_c_abi.cpp
            runtime/gameplay_service/timing_module.cpp
        DEPENDS audio chart_pipeline isolation note_pipeline
        PUBLIC_LINKS ark_arcaea_bindings
    )

    ark_add_runtime_module(
        ID gameplay
        KIND KERNEL
        INCLUDES runtime/gameplay_service/gameplay/include
        SOURCES
            runtime/gameplay_service/gameplay_context.cpp
            runtime/gameplay_service/gameplay_chart.cpp
            runtime/gameplay_service/gameplay_notes.cpp
            runtime/gameplay_service/gameplay_seek.cpp
            runtime/gameplay_service/gameplay_track.cpp
            runtime/gameplay_service/gameplay_visuals_service.cpp
            runtime/gameplay_service/gameplay_c_abi_bridge.cpp
            runtime/gameplay_service/gameplay_module.cpp
        PUBLIC_DEPENDS catalog note_pipeline telemetry ui_bridge
        DEPENDS audio isolation live_catalog vfs chart_pipeline scene_lifecycle timing touch
        PUBLIC_LINKS ark_arcaea_bindings
    )

    ark_add_runtime_module(
        ID anomaly
        KIND KERNEL
        INCLUDES runtime/anomaly_service/include
        SOURCES
            runtime/anomaly_service/anomaly_service.cpp
            runtime/anomaly_service/specialscene_manifest.cpp
            runtime/anomaly_service/anomaly_module.cpp
        PUBLIC_DEPENDS isolation
        DEPENDS gameplay
        PUBLIC_LINKS ark_arcaea_bindings
        EXTRA_LINKS ark_data
    )

    ark_add_runtime_module(
        ID gfx
        KIND KERNEL
        INCLUDES runtime/graphics_service/include
        SOURCES
            runtime/graphics_service/graphics_media_service.cpp
            runtime/graphics_service/graphics_post_service.cpp
            runtime/graphics_service/gfx_module.cpp
        DEPENDS audio gameplay isolation note_pipeline ui_bridge vfs
        PUBLIC_LINKS ark_arcaea_bindings
    )

    ark_add_runtime_module(
        ID input_pipeline
        KIND KERNEL
        INCLUDES runtime/input_pipeline/include
        SOURCES
            runtime/input_pipeline/advanced_input_service.cpp
            runtime/input_pipeline/input_judge_ext_service.cpp
            runtime/input_pipeline/input_pipeline_module.cpp
        PUBLIC_DEPENDS gameplay telemetry touch
        DEPENDS chart_pipeline isolation
        PUBLIC_LINKS ark_arcaea_bindings
    )

    ark_add_runtime_module(
        ID song_select
        KIND KERNEL
        INCLUDES runtime/song_select_service/include
        SOURCES
            runtime/song_select_service/song_select_c_abi.cpp
            runtime/song_select_service/song_select_service.cpp
            runtime/song_select_service/selection_model.cpp
            runtime/song_select_service/display_override.cpp
            runtime/song_select_service/native_object_resolver.cpp
            runtime/song_select_service/result_projection.cpp
            runtime/song_select_service/launch_coordinator.cpp
            runtime/song_select_service/song_launch.cpp
            runtime/song_select_service/song_select_module.cpp
        PUBLIC_DEPENDS catalog storage
        DEPENDS gameplay isolation live_catalog registry ui_bridge scene_lifecycle
        EXTRA_LINKS ark_arcaea_bindings
    )

    ark_add_runtime_module(
        ID i18n_theme
        KIND KERNEL
        INCLUDES runtime/i18n_theme_service/include
        SOURCES
            runtime/i18n_theme_service/i18n_theme_service.cpp
            runtime/i18n_theme_service/i18n_theme_module.cpp
        PUBLIC_DEPENDS ui_bridge
        DEPENDS audio gameplay scene_lifecycle song_select vfs
        PUBLIC_LINKS ark_arcaea_bindings
    )

    ark_add_runtime_module(
        ID webview
        KIND KERNEL
        INCLUDES runtime/webview_service/include
        SOURCES
            runtime/webview_service/webview_service.cpp
            runtime/webview_service/webview_module.cpp
    )

    ark_add_runtime_module(
        ID native_menu
        KIND KERNEL
        INCLUDES runtime/ui_service/native_menu/include
        SOURCES
            runtime/ui_service/native_menu_service.cpp
            runtime/ui_service/settings_ui_injector.cpp
            runtime/ui_service/web_settings_renderer.cpp
            runtime/ui_service/native_menu_module.cpp
        PUBLIC_DEPENDS storage touch ui_bridge webview
        DEPENDS gameplay
        PUBLIC_LINKS ark_arcaea_bindings
    )
endfunction()

function(ark_define_composition_libraries)
    ark_add_runtime_library(
        ID lua_anomaly
        CMAKE_TARGET ark_lua_anomaly
        LAYER COMPOSITION
        PRIVATE_INCLUDES runtime/lua_projection/include
        SOURCES
            runtime/lua_projection/anomaly_lua_bind.cpp
        DEPENDS script_host anomaly
    )

    ark_add_runtime_library(
        ID lua_audio
        CMAKE_TARGET ark_lua_audio
        LAYER COMPOSITION
        PRIVATE_INCLUDES runtime/lua_projection/include
        SOURCES
            runtime/lua_projection/audio_lua_bind.cpp
        DEPENDS script_host audio isolation ui_bridge vfs live_catalog host_base
    )

    ark_add_runtime_library(
        ID lua_catalog_values
        CMAKE_TARGET ark_lua_catalog_values
        LAYER COMPOSITION
        INCLUDES runtime/lua_projection/catalog_values/include
        SOURCES
            runtime/lua_projection/catalog_values/catalog_values.cpp
        DEPENDS catalog script_host
    )

    ark_add_runtime_library(
        ID lua_chart_pipeline
        CMAKE_TARGET ark_lua_chart_pipeline
        LAYER COMPOSITION
        PRIVATE_INCLUDES runtime/lua_projection/include
        SOURCES
            runtime/lua_projection/chart_pipeline_lua_bind.cpp
        DEPENDS script_host chart_pipeline
    )

    ark_add_runtime_library(
        ID lua_charts
        CMAKE_TARGET ark_lua_charts
        LAYER COMPOSITION
        PRIVATE_INCLUDES runtime/lua_projection/include
        SOURCES
            runtime/lua_projection/charts_lua_bind.cpp
        DEPENDS script_host catalog isolation lua_catalog_values
    )

    ark_add_runtime_library(
        ID lua_gameplay
        CMAKE_TARGET ark_lua_gameplay
        LAYER COMPOSITION
        PRIVATE_INCLUDES runtime/lua_projection/include
        SOURCES
            runtime/lua_projection/gameplay_lua_bind.cpp
        DEPENDS script_host gameplay timing telemetry note_pipeline catalog isolation ui_bridge lua_catalog_values
    )

    ark_add_runtime_library(
        ID lua_gfx
        CMAKE_TARGET ark_lua_gfx
        LAYER COMPOSITION
        PRIVATE_INCLUDES runtime/lua_projection/include
        SOURCES
            runtime/lua_projection/gfx_lua_bind.cpp
        DEPENDS script_host gfx
    )

    ark_add_runtime_library(
        ID lua_history
        CMAKE_TARGET ark_lua_history
        LAYER COMPOSITION
        PRIVATE_INCLUDES runtime/lua_projection/include
        SOURCES
            runtime/lua_projection/history_lua_bind.cpp
        DEPENDS script_host storage isolation
    )

    ark_add_runtime_library(
        ID lua_i18n_theme
        CMAKE_TARGET ark_lua_i18n_theme
        LAYER COMPOSITION
        PRIVATE_INCLUDES runtime/lua_projection/include
        SOURCES
            runtime/lua_projection/i18n_theme_lua_bind.cpp
        DEPENDS script_host i18n_theme
    )

    ark_add_runtime_library(
        ID lua_import_assets
        CMAKE_TARGET ark_lua_import_assets
        LAYER COMPOSITION
        PRIVATE_INCLUDES runtime/lua_projection/include
        SOURCES
            runtime/lua_projection/import_assets_lua_bind.cpp
        DEPENDS script_host storage platform_bridge
    )

    ark_add_runtime_library(
        ID lua_input_pipeline
        CMAKE_TARGET ark_lua_input_pipeline
        LAYER COMPOSITION
        PRIVATE_INCLUDES runtime/lua_projection/include
        SOURCES
            runtime/lua_projection/input_pipeline_lua_bind.cpp
        DEPENDS script_host input_pipeline note_pipeline touch
    )

    ark_add_runtime_library(
        ID lua_ipc
        CMAKE_TARGET ark_lua_ipc
        LAYER COMPOSITION
        PRIVATE_INCLUDES runtime/lua_projection/include
        SOURCES
            runtime/lua_projection/ipc_lua_bind.cpp
        DEPENDS script_host ipc
    )

    ark_add_runtime_library(
        ID lua_live_catalog
        CMAKE_TARGET ark_lua_live_catalog
        LAYER COMPOSITION
        PRIVATE_INCLUDES runtime/lua_projection/include
        SOURCES
            runtime/lua_projection/live_catalog_lua_bind.cpp
        DEPENDS script_host live_catalog catalog isolation ui_bridge lua_catalog_values
    )

    ark_add_runtime_library(
        ID lua_manager
        CMAKE_TARGET ark_lua_manager
        LAYER COMPOSITION
        PRIVATE_INCLUDES runtime/lua_projection/include
        SOURCES
            runtime/lua_projection/manager_lua_bind.cpp
        DEPENDS script_host safety mod_discovery
    )

    ark_add_runtime_library(
        ID lua_net
        CMAKE_TARGET ark_lua_net
        LAYER COMPOSITION
        PRIVATE_INCLUDES runtime/lua_projection/include
        SOURCES
            runtime/lua_projection/net_lua_bind.cpp
        DEPENDS script_host net
    )

    ark_add_runtime_library(
        ID lua_note_pipeline
        CMAKE_TARGET ark_lua_note_pipeline
        LAYER COMPOSITION
        PRIVATE_INCLUDES runtime/lua_projection/include
        SOURCES
            runtime/lua_projection/note_pipeline_lua_bind.cpp
        DEPENDS script_host note_pipeline host_base
    )

    ark_add_runtime_library(
        ID lua_object
        CMAKE_TARGET ark_lua_object
        LAYER COMPOSITION
        PRIVATE_INCLUDES
            runtime/lua_projection/include
            runtime/lua_projection/private/include
        SOURCES
            runtime/lua_projection/object_lua_bind.cpp
        DEPENDS script_host catalog live_catalog
    )

    ark_add_runtime_library(
        ID lua_parser
        CMAKE_TARGET ark_lua_parser
        LAYER COMPOSITION
        PRIVATE_INCLUDES
            runtime/lua_projection/include
            runtime/lua_projection/private/include
        SOURCES
            runtime/lua_projection/parser_lua_bind.cpp
        DEPENDS script_host catalog host_base
    )

    ark_add_runtime_library(
        ID lua_pause_ui
        CMAKE_TARGET ark_lua_pause_ui
        LAYER COMPOSITION
        PRIVATE_INCLUDES runtime/lua_projection/include
        SOURCES
            runtime/lua_projection/pause_ui_lua_bind.cpp
        DEPENDS script_host native_menu
    )

    ark_add_runtime_library(
        ID lua_platform
        CMAKE_TARGET ark_lua_platform
        LAYER COMPOSITION
        PRIVATE_INCLUDES runtime/lua_projection/include
        SOURCES
            runtime/lua_projection/platform_lua_bind.cpp
        DEPENDS script_host platform_bridge storage isolation
    )

    ark_add_runtime_library(
        ID lua_reflect
        CMAKE_TARGET ark_lua_reflect
        LAYER COMPOSITION
        PRIVATE_INCLUDES runtime/lua_projection/include
        SOURCES
            runtime/lua_projection/reflect_lua_bind.cpp
            runtime/lua_projection/reflect_engine.cpp
        DEPENDS script_host ui_bridge isolation host_base
        EXTRA_LINKS ark_arcaea_bindings
    )

    ark_add_runtime_library(
        ID lua_registry_hooks
        CMAKE_TARGET ark_lua_registry_hooks
        LAYER COMPOSITION
        PRIVATE_INCLUDES runtime/lua_projection/include
        SOURCES
            runtime/lua_projection/registry_hooks_lua_bind.cpp
        DEPENDS script_host registry host_base
    )

    ark_add_runtime_library(
        ID lua_scenes
        CMAKE_TARGET ark_lua_scenes
        LAYER COMPOSITION
        PRIVATE_INCLUDES runtime/lua_projection/include
        SOURCES
            runtime/lua_projection/scenes_lua_bind.cpp
        DEPENDS script_host gameplay scene_lifecycle ui_bridge song_select host_base
    )

    ark_add_runtime_library(
        ID lua_settings
        CMAKE_TARGET ark_lua_settings
        LAYER COMPOSITION
        PRIVATE_INCLUDES runtime/lua_projection/include
        SOURCES
            runtime/lua_projection/settings_lua_bind.cpp
        DEPENDS script_host native_menu storage
    )

    ark_add_runtime_library(
        ID lua_song_select
        CMAKE_TARGET ark_lua_song_select
        LAYER COMPOSITION
        PRIVATE_INCLUDES runtime/lua_projection/include
        SOURCES
            runtime/lua_projection/song_select_lua_bind.cpp
        DEPENDS script_host song_select gameplay catalog storage ui_bridge lua_catalog_values
    )

    ark_add_runtime_library(
        ID lua_storage
        CMAKE_TARGET ark_lua_storage
        LAYER COMPOSITION
        PRIVATE_INCLUDES runtime/lua_projection/include
        SOURCES
            runtime/lua_projection/storage_lua_bind.cpp
        DEPENDS script_host storage
    )

    ark_add_runtime_library(
        ID lua_ui_fx
        CMAKE_TARGET ark_lua_ui_fx
        LAYER COMPOSITION
        PRIVATE_INCLUDES runtime/lua_projection/include
        SOURCES
            runtime/lua_projection/ui_fx_lua_bind.cpp
        DEPENDS script_host touch ui_bridge
    )

    ark_add_runtime_library(
        ID lua_ui_tree
        CMAKE_TARGET ark_lua_ui_tree
        LAYER COMPOSITION
        PRIVATE_INCLUDES runtime/lua_projection/include
        SOURCES
            runtime/lua_projection/ui_tree_lua_bind.cpp
        DEPENDS script_host ui_bridge
    )

    ark_add_runtime_library(
        ID lua_vfs
        CMAKE_TARGET ark_lua_vfs
        LAYER COMPOSITION
        PRIVATE_INCLUDES runtime/lua_projection/include
        SOURCES
            runtime/lua_projection/vfs_lua_bind.cpp
        DEPENDS script_host vfs storage isolation data platform_bridge scene_lifecycle
    )

    ark_add_runtime_library(
        ID lua_wasm
        CMAKE_TARGET ark_lua_wasm
        LAYER COMPOSITION
        PRIVATE_INCLUDES runtime/lua_projection/include
        SOURCES
            runtime/lua_projection/wasm_lua_bind.cpp
        DEPENDS script_host wasm_host
    )

    ark_add_runtime_library(
        ID lua_webview
        CMAKE_TARGET ark_lua_webview
        LAYER COMPOSITION
        PRIVATE_INCLUDES runtime/lua_projection/include
        SOURCES
            runtime/lua_projection/webview_lua_bind.cpp
        DEPENDS script_host native_menu platform_bridge scene_lifecycle storage webview
    )

    ark_add_runtime_library(
        ID lua_projection
        CMAKE_TARGET ark_lua_projection
        LAYER COMPOSITION
        INCLUDES runtime/lua_projection/include
        SOURCES
            runtime/lua_projection/lua_projection.cpp
        PUBLIC_DEPENDS host_base script_host
        DEPENDS anomaly telemetry lua_anomaly lua_audio lua_chart_pipeline lua_charts lua_gameplay lua_gfx lua_history lua_i18n_theme lua_import_assets lua_input_pipeline lua_ipc lua_live_catalog lua_manager lua_net lua_note_pipeline lua_object lua_parser lua_pause_ui lua_platform lua_reflect lua_registry_hooks lua_scenes lua_settings lua_song_select lua_storage lua_ui_fx lua_ui_tree lua_vfs lua_wasm lua_webview
    )

    ark_add_runtime_library(
        ID kernel
        CMAKE_TARGET ark_kernel
        LAYER COMPOSITION
        INCLUDES runtime/host/include
        SOURCES
            runtime/host/builtin_mod_bundle.cpp
            runtime/host/first_party_extension_loader.cpp
            runtime/host/platform_ui_registration.cpp
            runtime/host/developer_tools_registration.cpp
            runtime/host/manager_commands.cpp
            runtime/host/script_environment.cpp
            runtime/host/shadow_vtable_registration.cpp
            runtime/host/runtime_host.cpp
            runtime/host/host_capabilities.cpp
            runtime/host/host_diagnostics_service.cpp
            runtime/host/wasm_host_imports.cpp
            runtime/kernel_modules.cpp
        GENERATED_SOURCES ARK_BUILTIN_BUNDLE_CPP ARK_BUILTIN_FONT_BLOB_CPP
        CODEGEN_DEPENDENCIES ark_builtin_mods_bundle
        PUBLIC_DEPENDS host_base script_host wasm_host safety mod_discovery lua_projection
        DEPENDS data
        LINK_ALL_KERNEL_MODULES
        EXTRA_LINKS ark_arcaea_bindings ark_miniz
    )

    ark_add_runtime_library(
        ID runtime
        CMAKE_TARGET ark_runtime
        LAYER COMPOSITION
        INCLUDES runtime/extensions/include
        PRIVATE_GENERATED_INCLUDE
        SOURCES
            runtime/extensions/first_party_extensions.cpp
        CODEGEN_DEPENDENCIES ark_first_party_extension_manifests
        PUBLIC_DEPENDS kernel
        DEPENDS mod_discovery
        PUBLIC_COMPILE_DEFINITIONS
            "ARK_EXT_PRESENTATION=$<BOOL:${ARK_EXT_PRESENTATION}>"
            "ARK_EXT_PLAY=$<BOOL:${ARK_EXT_PLAY}>"
            "ARK_EXT_OPS=$<BOOL:${ARK_EXT_OPS}>"
    )
endfunction()
