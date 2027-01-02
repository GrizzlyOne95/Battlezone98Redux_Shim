cmake_minimum_required(VERSION 3.20)
project(BzrNetProtocolTests LANGUAGES CXX)

# Linux CMake/CTest harness for the engine-independent unit tests. Every
# target here is a self-contained executable (no game engine linkage) so the
# suite can be configured, built, and run with plain CMake + CTest:
#   cmake -S tests -B tests/build && cmake --build tests/build -j && ctest --test-dir tests/build --output-on-failure
enable_testing()
add_executable(socket_tunnel_protocol_tests socket_tunnel_protocol_tests.cpp)
target_include_directories(socket_tunnel_protocol_tests PRIVATE ../include)
target_compile_features(socket_tunnel_protocol_tests PRIVATE cxx_std_17)
add_test(NAME socket_tunnel_protocol_tests COMMAND socket_tunnel_protocol_tests)
add_executable(steam_tunnel_policy_tests steam_tunnel_policy_tests.cpp)
target_include_directories(steam_tunnel_policy_tests PRIVATE ../include)
target_compile_features(steam_tunnel_policy_tests PRIVATE cxx_std_17)
add_test(NAME steam_tunnel_policy_tests COMMAND steam_tunnel_policy_tests)
add_executable(campaign_manifest_id_tests campaign_manifest_id_tests.cpp)
target_include_directories(campaign_manifest_id_tests PRIVATE ../include)
target_compile_features(campaign_manifest_id_tests PRIVATE cxx_std_17)
add_test(NAME campaign_manifest_id_tests COMMAND campaign_manifest_id_tests)
add_executable(gog_workshop_download_policy_tests gog_workshop_download_policy_tests.cpp)
target_include_directories(gog_workshop_download_policy_tests PRIVATE ../include)
target_compile_features(gog_workshop_download_policy_tests PRIVATE cxx_std_17)
add_test(NAME gog_workshop_download_policy_tests COMMAND gog_workshop_download_policy_tests)
add_executable(lua_alert_queue_tests lua_alert_queue_tests.cpp)
target_include_directories(lua_alert_queue_tests PRIVATE ../include)
target_compile_features(lua_alert_queue_tests PRIVATE cxx_std_17)
add_test(NAME lua_alert_queue_tests COMMAND lua_alert_queue_tests)
add_executable(sun_flare_occlusion_policy_tests sun_flare_occlusion_policy_tests.cpp)
target_include_directories(sun_flare_occlusion_policy_tests PRIVATE ../include)
target_compile_features(sun_flare_occlusion_policy_tests PRIVATE cxx_std_17)
add_test(NAME sun_flare_occlusion_policy_tests COMMAND sun_flare_occlusion_policy_tests)

add_executable(dx11_soft_particles_policy_tests dx11_soft_particles_policy_tests.cpp)
target_include_directories(dx11_soft_particles_policy_tests PRIVATE ../include)
target_compile_features(dx11_soft_particles_policy_tests PRIVATE cxx_std_17)
target_compile_definitions(dx11_soft_particles_policy_tests PRIVATE
    OPENSHIM_FIXEDFUNC_SM4="${CMAKE_CURRENT_SOURCE_DIR}/../resources/renderer/enhanced/openshim_dx11_fixedfunc-sm4.hlsl")
add_test(NAME dx11_soft_particles_policy_tests COMMAND dx11_soft_particles_policy_tests)

if(WIN32 AND MSVC AND CMAKE_SIZEOF_VOID_P EQUAL 4)
    add_executable(map_description_bounds_tests map_description_bounds_tests.cpp)
    target_include_directories(map_description_bounds_tests PRIVATE ../include ../third_party)
    target_compile_features(map_description_bounds_tests PRIVATE cxx_std_17)
    target_compile_options(map_description_bounds_tests PRIVATE /W4 /WX)
    target_compile_definitions(map_description_bounds_tests PRIVATE
        BZR_PATCHES_JSON="${CMAKE_CURRENT_SOURCE_DIR}/../scripts/patches.json")
    add_test(NAME map_description_bounds_tests COMMAND map_description_bounds_tests)
endif()
add_executable(frame_bridge_layer_policy_tests frame_bridge_layer_policy_tests.cpp)
target_include_directories(frame_bridge_layer_policy_tests PRIVATE ../include)
target_compile_features(frame_bridge_layer_policy_tests PRIVATE cxx_std_17)
add_test(NAME frame_bridge_layer_policy_tests COMMAND frame_bridge_layer_policy_tests)

add_executable(planet_video_policy_tests planet_video_policy_tests.cpp)
target_include_directories(planet_video_policy_tests PRIVATE ../include)
target_compile_features(planet_video_policy_tests PRIVATE cxx_std_17)
if(MSVC)
    target_compile_options(planet_video_policy_tests PRIVATE /W4 /WX)
else()
    target_compile_options(planet_video_policy_tests PRIVATE -Wall -Wextra -Werror)
endif()
add_test(NAME planet_video_policy_tests COMMAND planet_video_policy_tests)

add_executable(p2p_reliable_send_policy_tests p2p_reliable_send_policy_tests.cpp)
target_include_directories(p2p_reliable_send_policy_tests PRIVATE ../include)
target_compile_features(p2p_reliable_send_policy_tests PRIVATE cxx_std_14)
add_test(NAME p2p_reliable_send_policy_tests COMMAND p2p_reliable_send_policy_tests)

add_executable(p2p_early_unreliable_policy_tests p2p_early_unreliable_policy_tests.cpp)
target_include_directories(p2p_early_unreliable_policy_tests PRIVATE ../include)
target_compile_features(p2p_early_unreliable_policy_tests PRIVATE cxx_std_14)
add_test(NAME p2p_early_unreliable_policy_tests COMMAND p2p_early_unreliable_policy_tests)

add_executable(remote_smoothing_policy_tests remote_smoothing_policy_tests.cpp)
target_include_directories(remote_smoothing_policy_tests PRIVATE ../include)
target_compile_features(remote_smoothing_policy_tests PRIVATE cxx_std_14)
add_test(NAME remote_smoothing_policy_tests COMMAND remote_smoothing_policy_tests)
add_executable(remote_pose_hold_policy_tests remote_pose_hold_policy_tests.cpp)
target_include_directories(remote_pose_hold_policy_tests PRIVATE ../include)
target_compile_features(remote_pose_hold_policy_tests PRIVATE cxx_std_14)
add_test(NAME remote_pose_hold_policy_tests COMMAND remote_pose_hold_policy_tests)

add_executable(net_send_interval_policy_tests net_send_interval_policy_tests.cpp)
target_include_directories(net_send_interval_policy_tests PRIVATE ../include)
target_compile_features(net_send_interval_policy_tests PRIVATE cxx_std_14)
add_test(NAME net_send_interval_policy_tests COMMAND net_send_interval_policy_tests)

if(WIN32)
    execute_process(COMMAND powershell -NoProfile -ExecutionPolicy Bypass -File
        "${CMAKE_CURRENT_SOURCE_DIR}/../scripts/Fetch-SteamNetworkingHeaders.ps1"
        RESULT_VARIABLE STEAM_HEADERS_RESULT)
    if(NOT STEAM_HEADERS_RESULT EQUAL 0)
        message(FATAL_ERROR "Failed to fetch pinned Steam networking headers")
    endif()
    add_executable(socket_tunnel_config_tests socket_tunnel_config_tests.cpp
        ../src/patches/socket_tunnel.cpp ../src/patches/socket_tunnel_client.cpp
        ../src/patches/steam_tunnel_transport.cpp)
    target_include_directories(socket_tunnel_config_tests PRIVATE ../include ../third_party/steam-networking)
    target_compile_features(socket_tunnel_config_tests PRIVATE cxx_std_17)
    target_link_libraries(socket_tunnel_config_tests PRIVATE ws2_32)
    foreach(mode disabled steam invalid steam_invalid borrowed startup bridge_exclusive bridge_invalid bridge_borrowed bridge_auto_gog bridge_auto_guest)
        add_test(NAME socket_tunnel_config_${mode} COMMAND socket_tunnel_config_tests ${mode})
        set_tests_properties(socket_tunnel_config_${mode} PROPERTIES TIMEOUT 5)
    endforeach()
    add_executable(steam_tunnel_fixture steam_tunnel_fixture.cpp ../src/patches/socket_tunnel.cpp)
    target_include_directories(steam_tunnel_fixture PRIVATE ../include)
    target_compile_features(steam_tunnel_fixture PRIVATE cxx_std_17)
    target_link_libraries(steam_tunnel_fixture PRIVATE ws2_32)
    set_tests_properties(socket_tunnel_config_startup PROPERTIES RESOURCE_LOCK socket_tunnel_ports)
    add_executable(iat_patch_tests iat_patch_tests.cpp)
    target_include_directories(iat_patch_tests PRIVATE ../include)
    target_compile_features(iat_patch_tests PRIVATE cxx_std_17)
    if(MSVC)
        target_compile_options(iat_patch_tests PRIVATE /W4 /WX)
    endif()
    add_test(NAME iat_patch_tests COMMAND iat_patch_tests)

    add_executable(win32_last_error_scope_tests win32_last_error_scope_tests.cpp)
    target_include_directories(win32_last_error_scope_tests PRIVATE ../include)
    target_compile_features(win32_last_error_scope_tests PRIVATE cxx_std_14)
    target_link_libraries(win32_last_error_scope_tests PRIVATE ws2_32)
    add_test(NAME win32_last_error_scope_tests COMMAND win32_last_error_scope_tests)
endif()

# Qualification tooling has pure host seams. Neither test requires the private
# executable, Windows process APIs, Frida, pefile or capstone.
find_package(Python3 QUIET COMPONENTS Interpreter)
if(Python3_Interpreter_FOUND)
    if(WIN32)
        add_test(NAME steam_tunnel_runtime_test COMMAND "${Python3_EXECUTABLE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/steam_tunnel_runtime_test.py" "$<TARGET_FILE:steam_tunnel_fixture>")
        set_tests_properties(steam_tunnel_runtime_test PROPERTIES TIMEOUT 60 RUN_SERIAL TRUE)
    endif()
    # Full audit needs the GOG exe; without it only the patches.json rows are
    # checked and the test reports skipped (exit 77).
    add_test(NAME vtable_hook_audit
        COMMAND "${Python3_EXECUTABLE}" -I "${CMAKE_CURRENT_SOURCE_DIR}/../scripts/audit_vtable_hooks.py")
    set_tests_properties(vtable_hook_audit PROPERTIES SKIP_RETURN_CODE 77)
    # Every ACTIVE_PATCHES row and patches.json patch needs a Docs/STRESS_COVERAGE.md row.
    add_test(NAME stress_coverage_manifest_check
        COMMAND "${Python3_EXECUTABLE}" -I "${CMAKE_CURRENT_SOURCE_DIR}/../scripts/check_stress_coverage.py")
    # The record release.yml needs before it publishes a v* tag (#1311).
    add_test(NAME release_qualification_tests
        COMMAND "${Python3_EXECUTABLE}" -I "${CMAKE_CURRENT_SOURCE_DIR}/release_qualification_tests.py")
    # Ratchet: no new bare engine-address literals (scripts/engine_literal_allowlist.txt).
    add_test(NAME engine_literal_ratchet
        COMMAND "${Python3_EXECUTABLE}" -I "${CMAKE_CURRENT_SOURCE_DIR}/../scripts/check_engine_literals.py")
    # scripts/early_addresses.ini must be what gen_early_addresses.py makes from patches.json.
    add_test(NAME early_addresses_ini_check
        COMMAND "${Python3_EXECUTABLE}" -I "${CMAKE_CURRENT_SOURCE_DIR}/../scripts/gen_early_addresses.py" --check)
    add_test(NAME planet_video_catalog_tests
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/planet_video_catalog_tests.py")
    add_test(NAME game_state_receiver_tests
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/game_state_receiver_tests.py")
    add_test(NAME frame_bridge_scene_layer_inspection_tests
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/frame_bridge_scene_layer_inspection_tests.py")
    execute_process(COMMAND "${Python3_EXECUTABLE}" -c "import PIL"
        RESULT_VARIABLE OPENSHIM_PIL_IMPORT_RESULT OUTPUT_QUIET ERROR_QUIET)
    if(OPENSHIM_PIL_IMPORT_RESULT EQUAL 0)
        add_test(NAME frame_bridge_capture_pack_tests
            COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/frame_bridge_capture_pack_tests.py")
        add_test(NAME terrain_paint_pack_tests
            COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/terrain_paint_pack_tests.py")
        execute_process(COMMAND "${Python3_EXECUTABLE}" -c "import numpy"
            RESULT_VARIABLE OPENSHIM_NUMPY_IMPORT_RESULT OUTPUT_QUIET ERROR_QUIET)
        if(OPENSHIM_NUMPY_IMPORT_RESULT EQUAL 0)
            add_test(NAME terrain_autopaint_tests
                COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/terrain_autopaint_tests.py")
            # The C++ live generator against the Python builder on a synthetic map.
            add_test(NAME terrain_live_paint_parity
                COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/terrain_live_paint_parity.py"
                    --generator $<TARGET_FILE:terrain_live_paint_tests>)
        endif()
        add_test(NAME terrain_hd_pack_tests
            COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/terrain_hd_pack_tests.py")
        add_test(NAME terrain_surface_pack_tests
            COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/terrain_surface_pack_tests.py")
    else()
        message(STATUS "terrain_hd_pack_tests needs Pillow; install it to qualify texture pack changes")
    endif()
    # The English column is generated from the C++ text; a stale table fails here.
    add_test(NAME options_ui_l10n_sync_check
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/../scripts/sync_options_localization.py" --check)
    # The built-in subtitle table is generated; a hand edit that breaks its format fails here.
    add_test(NAME subtitle_transcripts_check
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/../scripts/sync_subtitle_transcripts.py" --check)
    add_test(NAME ui_tiles_consistency_tests
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/ui_tiles_consistency_tests.py")
    add_test(NAME weapon_presentation_live_capture_tests
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/../reverse_engineering/test_weapon_presentation_live.py")
endif()
find_program(OPENSHIM_NODE_EXECUTABLE NAMES node nodejs)
if(OPENSHIM_NODE_EXECUTABLE)
    add_test(NAME terrain_paint_codec_tests
        COMMAND "${OPENSHIM_NODE_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/terrain_paint_codec_tests.js")
    add_test(NAME weapon_presentation_probe_tests
        COMMAND "${OPENSHIM_NODE_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/../reverse_engineering/test_weapon_presentation_probe.js")
endif()

# The common case: the listed sources, ../include, one C++ standard, warnings
# as errors on both compilers, and a CTest entry named after the target.
# Targets that need anything else (definitions, libraries, a Windows-only
# guard) are written out in full below.
function(openshim_add_test name)
    cmake_parse_arguments(ARG "" "STD" "SOURCES" ${ARGN})
    add_executable(${name} ${ARG_SOURCES})
    target_include_directories(${name} PRIVATE ../include)
    target_compile_features(${name} PRIVATE cxx_std_${ARG_STD})
    if(MSVC)
        target_compile_options(${name} PRIVATE /W4 /WX)
    else()
        target_compile_options(${name} PRIVATE -Wall -Wextra -Werror)
    endif()
    add_test(NAME ${name} COMMAND ${name})
endfunction()

openshim_add_test(camera_fov_policy_tests STD 17 SOURCES camera_fov_policy_tests.cpp)
openshim_add_test(camera_shake_policy_tests STD 17 SOURCES camera_shake_policy_tests.cpp)
openshim_add_test(gas_record_guard_tests STD 17 SOURCES gas_record_guard_tests.cpp)
openshim_add_test(scrap_render_policy_tests STD 17 SOURCES scrap_render_policy_tests.cpp)
openshim_add_test(coop_production_sharing_policy_tests STD 17 SOURCES coop_production_sharing_policy_tests.cpp)
openshim_add_test(pool_draw_distance_policy_tests STD 17 SOURCES pool_draw_distance_policy_tests.cpp)
openshim_add_test(ordnance_entity_leak_policy_tests STD 17 SOURCES ordnance_entity_leak_policy_tests.cpp)
openshim_add_test(live_object_gate_tests STD 14 SOURCES live_object_gate_tests.cpp)
openshim_add_test(dx11_enhanced_refraction_policy_tests STD 17 SOURCES dx11_enhanced_refraction_policy_tests.cpp)
openshim_add_test(dx11_ssao_tests STD 17 SOURCES dx11_ssao_tests.cpp)
openshim_add_test(dx11_volumetric_fog_tests STD 17 SOURCES dx11_volumetric_fog_tests.cpp)
openshim_add_test(dx11_cinematic_look_tests STD 17 SOURCES dx11_cinematic_look_tests.cpp)
target_compile_definitions(dx11_cinematic_look_tests PRIVATE
    OPENSHIM_CINEMATIC_LOOK_SOURCE="${CMAKE_CURRENT_SOURCE_DIR}/../src/patches/dx11_cinematic_look.cpp")
openshim_add_test(dx11_brightness_policy_tests STD 17 SOURCES dx11_brightness_policy_tests.cpp)
target_compile_definitions(dx11_brightness_policy_tests PRIVATE
    OPENSHIM_BRIGHTNESS_SOURCE="${CMAKE_CURRENT_SOURCE_DIR}/../src/patches/dx11_brightness.cpp")
target_compile_definitions(dx11_ssao_tests PRIVATE
    OPENSHIM_ENHANCED_BASE_SM4="${CMAKE_CURRENT_SOURCE_DIR}/../resources/renderer/enhanced/openshim_enhanced_base-sm4.hlsl"
    OPENSHIM_ENHANCED_TERRAIN_SM4="${CMAKE_CURRENT_SOURCE_DIR}/../resources/renderer/enhanced/openshim_enhanced_terrain-sm4.hlsl")
openshim_add_test(briefing_pages_policy_tests STD 17 SOURCES briefing_pages_policy_tests.cpp)
openshim_add_test(lobby_briefing_policy_tests STD 17 SOURCES lobby_briefing_policy_tests.cpp)
openshim_add_test(skirmish_thumb_policy_tests STD 17 SOURCES skirmish_thumb_policy_tests.cpp)
openshim_add_test(skirmish_info_policy_tests STD 17 SOURCES skirmish_info_policy_tests.cpp)
openshim_add_test(mp_match_modifiers_policy_tests STD 17 SOURCES mp_match_modifiers_policy_tests.cpp)
openshim_add_test(save_label_policy_tests STD 17 SOURCES save_label_policy_tests.cpp)
openshim_add_test(save_list_policy_tests STD 17 SOURCES save_list_policy_tests.cpp)
openshim_add_test(database_policy_tests STD 17 SOURCES database_policy_tests.cpp)
openshim_add_test(campaign_reset_policy_tests STD 14 SOURCES campaign_reset_policy_tests.cpp)
openshim_add_test(lan_discovery_tests STD 17 SOURCES lan_discovery_tests.cpp)
openshim_add_test(lan_no_auth_policy_tests STD 17 SOURCES lan_no_auth_policy_tests.cpp)
openshim_add_test(embedded_lan_model_tests STD 17 SOURCES embedded_lan_model_tests.cpp ../src/network/embedded_lan_model.cpp)
if(WIN32)
    openshim_add_test(vtable_owner_tests STD 20 SOURCES vtable_owner_tests.cpp)
    openshim_add_test(lan_session_tests STD 17 SOURCES lan_session_tests.cpp ../src/patches/lan_session.cpp ../src/network/embedded_lan_host.cpp ../src/network/embedded_lan_model.cpp)
    target_link_libraries(lan_session_tests PRIVATE ws2_32 delayimp)
    if(MSVC)
        target_link_options(lan_session_tests PRIVATE /DELAYLOAD:ws2_32.dll)
    endif()
    set_tests_properties(lan_session_tests PROPERTIES SKIP_RETURN_CODE 77)
    add_executable(embedded_lan_host_fixture embedded_lan_host_fixture.cpp ../src/network/embedded_lan_host.cpp ../src/network/embedded_lan_model.cpp)
    target_include_directories(embedded_lan_host_fixture PRIVATE ../include)
    target_compile_features(embedded_lan_host_fixture PRIVATE cxx_std_17)
    if(MSVC)
        target_compile_options(embedded_lan_host_fixture PRIVATE /W4 /WX)
    endif()
    target_link_libraries(embedded_lan_host_fixture PRIVATE ws2_32 advapi32)
    find_package(Python3 COMPONENTS Interpreter QUIET)
    if(Python3_Interpreter_FOUND)
        execute_process(COMMAND ${Python3_EXECUTABLE} -c "import websockets" RESULT_VARIABLE LAN_WEBSOCKETS_AVAILABLE OUTPUT_QUIET ERROR_QUIET)
        if(LAN_WEBSOCKETS_AVAILABLE EQUAL 0)
            add_test(NAME embedded_lan_integration COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/embedded_lan_integration.py $<TARGET_FILE:embedded_lan_host_fixture>)
            set_tests_properties(embedded_lan_integration PROPERTIES RESOURCE_LOCK lan_host_ports TIMEOUT 45)
        endif()
    endif()
    set_tests_properties(lan_session_tests PROPERTIES RESOURCE_LOCK lan_host_ports)
endif()
openshim_add_test(hud_feedback_policy_tests STD 17 SOURCES hud_feedback_policy_tests.cpp)
openshim_add_test(local_damage_policy_tests STD 17 SOURCES local_damage_policy_tests.cpp)
openshim_add_test(sp_player_paint_policy_tests STD 17 SOURCES sp_player_paint_policy_tests.cpp)
openshim_add_test(craft_material_owner_policy_tests STD 17 SOURCES craft_material_owner_policy_tests.cpp)
openshim_add_test(craft_lights_policy_tests STD 17 SOURCES craft_lights_policy_tests.cpp)
openshim_add_test(scrap_probe_cache_policy_tests STD 17 SOURCES scrap_probe_cache_policy_tests.cpp)
openshim_add_test(smart_scavenger_policy_tests STD 17 SOURCES smart_scavenger_policy_tests.cpp)
openshim_add_test(damage_indicator_policy_tests STD 17 SOURCES damage_indicator_policy_tests.cpp)
openshim_add_test(contextual_hud_policy_tests STD 17 SOURCES contextual_hud_policy_tests.cpp)
openshim_add_test(hud_ownership_policy_tests STD 17 SOURCES hud_ownership_policy_tests.cpp)
openshim_add_test(frame_capture_size_tests STD 17 SOURCES frame_capture_size_tests.cpp)
openshim_add_test(frame_capture_list_tests STD 17 SOURCES frame_capture_list_tests.cpp)
openshim_add_test(hud_color_policy_tests STD 17 SOURCES hud_color_policy_tests.cpp)
openshim_add_test(hud_palette_policy_tests STD 17 SOURCES hud_palette_policy_tests.cpp)
openshim_add_test(engine_flame_color_tests STD 17 SOURCES engine_flame_color_tests.cpp)
openshim_add_test(construction_blob_faction_tests STD 17 SOURCES construction_blob_faction_tests.cpp)
openshim_add_test(faction_vfx_setting_tests STD 17 SOURCES faction_vfx_setting_tests.cpp)
openshim_add_test(ui_screen_fit_tests STD 17 SOURCES ui_screen_fit_tests.cpp)
openshim_add_test(ui_text_size_policy_tests STD 17 SOURCES ui_text_size_policy_tests.cpp)
openshim_add_test(menu_narration_policy_tests STD 17 SOURCES menu_narration_policy_tests.cpp)
openshim_add_test(shader_source_fingerprint_tests STD 17 SOURCES shader_source_fingerprint_tests.cpp)
openshim_add_test(dxbc_cache_policy_tests STD 17 SOURCES dxbc_cache_policy_tests.cpp)
openshim_add_test(dxbc_prewarm_policy_tests STD 17 SOURCES dxbc_prewarm_policy_tests.cpp)

add_executable(startup_sha256_tests startup_sha256_tests.cpp)
target_include_directories(startup_sha256_tests PRIVATE ../include)
target_compile_features(startup_sha256_tests PRIVATE cxx_std_17)
if(MSVC)
    target_compile_options(startup_sha256_tests PRIVATE /W4 /WX)
else()
    target_compile_options(startup_sha256_tests PRIVATE -Wall -Wextra -Werror)
endif()
if(WIN32)
    add_library(startup_hash_loader_fixture SHARED startup_hash_loader_fixture.cpp)
    add_dependencies(startup_sha256_tests startup_hash_loader_fixture)
    # Exercise the probe's negative control separately in a fresh process.
    add_test(NAME startup_sha256_loader_lock_tests COMMAND startup_sha256_tests
        $<TARGET_FILE:startup_hash_loader_fixture>)
    add_test(NAME startup_sha256_loader_control_tests COMMAND startup_sha256_tests
        $<TARGET_FILE:startup_hash_loader_fixture> --loader-control)
else()
    add_test(NAME startup_sha256_tests COMMAND startup_sha256_tests)
endif()

openshim_add_test(d3d11_buffer_mirror_policy_tests STD 17 SOURCES
    d3d11_buffer_mirror_policy_tests.cpp
)
openshim_add_test(d3d11_recovery_policy_tests STD 17 SOURCES d3d11_recovery_policy_tests.cpp)
openshim_add_test(frame_bridge_protocol_tests STD 17 SOURCES frame_bridge_protocol_tests.cpp)
openshim_add_test(frame_bridge_camera_tests STD 17 SOURCES frame_bridge_camera_tests.cpp)
openshim_add_test(frame_bridge_history_tests STD 17 SOURCES frame_bridge_history_tests.cpp)
openshim_add_test(frame_bridge_native_geometry_tests STD 17 SOURCES frame_bridge_native_geometry_tests.cpp)
openshim_add_test(frame_bridge_native_mesh_tests STD 17 SOURCES frame_bridge_native_mesh_tests.cpp)
openshim_add_test(frame_bridge_native_lease_tests STD 17 SOURCES frame_bridge_native_lease_tests.cpp)
openshim_add_test(ogre_entity_reload_tests STD 17 SOURCES
    ogre_entity_reload_tests.cpp
)
openshim_add_test(unit_damage_tests STD 20 SOURCES unit_damage_tests.cpp)
openshim_add_test(terrain_paint_tests STD 17 SOURCES terrain_paint_tests.cpp)
openshim_add_test(terrain_live_paint_tests STD 17 SOURCES terrain_live_paint_tests.cpp)
openshim_add_test(terrain_tess_defines_tests STD 17 SOURCES terrain_tess_defines_tests.cpp)
openshim_add_test(terrain_mesh_name_tests STD 17 SOURCES terrain_mesh_name_tests.cpp)
openshim_add_test(options_ui_l10n_tests STD 17 SOURCES options_ui_l10n_tests.cpp ../src/patches/options_ui_l10n.cpp)
target_compile_definitions(options_ui_l10n_tests PRIVATE
    OPENSHIM_L10N_TABLE="${CMAKE_CURRENT_SOURCE_DIR}/../resources/localization/openshim_localization.csv"
    OPENSHIM_SHIPPED_INI="${CMAKE_CURRENT_SOURCE_DIR}/../openshim.ini")
openshim_add_test(options_quality_preset_tests STD 17 SOURCES options_quality_preset_tests.cpp)

if(WIN32)
    openshim_add_test(terrain_paint_gpu_tests STD 17 SOURCES terrain_paint_gpu_tests.cpp)
    target_link_libraries(terrain_paint_gpu_tests PRIVATE d3d11 d3dcompiler)
    target_compile_definitions(terrain_paint_gpu_tests PRIVATE
        TERRAIN_TESS_SHADER_PATH="${CMAKE_CURRENT_SOURCE_DIR}/../resources/renderer/enhanced/openshim_terrain_tessellation_test.hlsl")
    openshim_add_test(terrain_hd_texture_copy_tests STD 17 SOURCES terrain_hd_texture_copy_tests.cpp)
    target_link_libraries(terrain_hd_texture_copy_tests PRIVATE d3d11)
    openshim_add_test(terrain_microrelief_gpu_tests STD 17 SOURCES terrain_microrelief_gpu_tests.cpp)
    target_link_libraries(terrain_microrelief_gpu_tests PRIVATE d3d11 d3dcompiler)
    target_compile_definitions(terrain_microrelief_gpu_tests PRIVATE
        TERRAIN_TESS_SHADER_PATH="${CMAKE_CURRENT_SOURCE_DIR}/../resources/renderer/enhanced/openshim_terrain_tessellation_test.hlsl")
    openshim_add_test(terrain_adaptive_gpu_tests STD 17 SOURCES terrain_adaptive_gpu_tests.cpp)
    target_link_libraries(terrain_adaptive_gpu_tests PRIVATE d3d11 d3dcompiler)
    target_compile_definitions(terrain_adaptive_gpu_tests PRIVATE
        TERRAIN_TESS_SHADER_PATH="${CMAKE_CURRENT_SOURCE_DIR}/../resources/renderer/enhanced/openshim_terrain_tessellation_test.hlsl")
    openshim_add_test(terrain_height_domain_gpu_tests STD 17 SOURCES terrain_height_domain_gpu_tests.cpp)
    target_link_libraries(terrain_height_domain_gpu_tests PRIVATE d3d11 d3dcompiler dxguid)
    openshim_add_test(terrain_height_hook_abi_tests STD 17 SOURCES terrain_height_hook_abi_tests.cpp)
    target_compile_definitions(terrain_height_domain_gpu_tests PRIVATE
        TERRAIN_TESS_SHADER_PATH="${CMAKE_CURRENT_SOURCE_DIR}/../resources/renderer/enhanced/openshim_terrain_tessellation_test.hlsl")
endif()

openshim_add_test(native_chunk_mesh_tests STD 20 SOURCES
    native_chunk_mesh_tests.cpp
    ../src/patches/native_chunk_mesh.cpp
    ../src/patches/native_chunk_cache.cpp
    ../src/patches/gib_flesh_texture.cpp
)

# SkinnedGibs offline check on a real skinned pilot: prints the runtime split
# (compare with scripts/export_gib_payloads.py). Only where the GOG test
# install and its ISDF Chronicles addon are present; the path can be
# overridden with -DOPENSHIM_GIB_SAMPLE_DIR=<dir with ispilo.mesh/ispcc.skeleton>.
set(OPENSHIM_GIB_SAMPLE_DIR "C:/Program Files (x86)/GOG Galaxy/Games/Battlezone 98 Redux/addon/ISDF Chronicles"
    CACHE PATH "Directory holding ispilo.mesh and ispcc.skeleton for the gib split check")
if(EXISTS "${OPENSHIM_GIB_SAMPLE_DIR}/ispilo.mesh" AND EXISTS "${OPENSHIM_GIB_SAMPLE_DIR}/ispcc.skeleton")
    add_test(NAME native_chunk_gibs_ispilo
        COMMAND native_chunk_mesh_tests --gibs "${OPENSHIM_GIB_SAMPLE_DIR}/ispilo.mesh"
                "${OPENSHIM_GIB_SAMPLE_DIR}/ispcc.skeleton")
endif()

openshim_add_test(native_chunk_prune_tests STD 20 SOURCES
    native_chunk_prune_tests.cpp
    ../src/patches/native_chunk_prune.cpp
)

openshim_add_test(shell_casing_physics_tests STD 20 SOURCES
    shell_casing_physics_tests.cpp
)

# PathBlockFaces: winding, ODF keys, grid contract (pure math), plus the
# offline dry check on the ISDF Chronicles subway underpass when the GOG test
# install is present (override with -DOPENSHIM_PATHBLOCK_SAMPLE_DIR=<dir>).
openshim_add_test(path_block_geometry_tests STD 17 SOURCES
    path_block_geometry_tests.cpp
)
set(OPENSHIM_PATHBLOCK_SAMPLE_DIR "C:/Program Files (x86)/GOG Galaxy/Games/Battlezone 98 Redux/addon/ISDF Chronicles"
    CACHE PATH "Directory holding bbsubtun.odf/.sdf and its .geo files for the PathBlockFaces dry check")
if(EXISTS "${OPENSHIM_PATHBLOCK_SAMPLE_DIR}/bbsubtun.sdf")
    add_test(NAME path_block_dry_check_bbsubtun
        COMMAND path_block_geometry_tests --dry "${OPENSHIM_PATHBLOCK_SAMPLE_DIR}" bbsubtun --expect-tunnel)
endif()

openshim_add_test(community_key_tests STD 17 SOURCES community_key_tests.cpp)
if(WIN32 AND MSVC)
    openshim_add_test(community_key_secret_win32_tests STD 17 SOURCES
        community_key_secret_win32_tests.cpp
        ../src/patches/community_key_secret.cpp
    )
    target_compile_definitions(community_key_secret_win32_tests PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
endif()
if(WIN32 AND MSVC)
    openshim_add_test(troubleshooting_bundle_tests STD 17 SOURCES
        troubleshooting_bundle_tests.cpp
        ../src/engine/troubleshooting_bundle.cpp
    )
endif()

openshim_add_test(bzrnet_protocol_tests STD 20 SOURCES
    bzrnet_protocol_tests.cpp
    ../src/patches/bzrnet_protocol.cpp
)

openshim_add_test(shim_log_tests STD 20 SOURCES
    shim_log_tests.cpp
    ../src/engine/shim_log_sink.cpp
    ../src/engine/shim_log_client.cpp
    ../src/engine/game_log_path.cpp
)

openshim_add_test(bzloader_catalog_tests STD 20 SOURCES
    bzloader_catalog_tests.cpp
    ../src/loader/bzloader_catalog.cpp
)

openshim_add_test(trn_codec_tests STD 20 SOURCES
    trn_codec_tests.cpp
    ../src/patches/trn_codec.cpp
)

openshim_add_test(bzn_analysis_tests STD 20 SOURCES
    bzn_analysis_tests.cpp
)

openshim_add_test(bzn_filename_identity_tests STD 20 SOURCES
    bzn_filename_identity_tests.cpp
)

openshim_add_test(bzn_save_path_tests STD 20 SOURCES
    bzn_save_path_tests.cpp
)

openshim_add_test(modern_rts_ai_tests STD 20 SOURCES
    modern_rts_ai_tests.cpp
)

if(WIN32 AND MSVC)
    if(CMAKE_SIZEOF_VOID_P EQUAL 4)
        openshim_add_test(hook_engine_thread_snapshot_tests STD 20 SOURCES
            hook_engine_thread_snapshot_tests.cpp
            ../src/engine/hook_engine.cpp
            ../src/engine/build_overlay.cpp
            ../src/engine/resolve_table.cpp
            ../src/patches/hook_patch_helpers.cpp
            ../src/engine/x86_length.cpp
        )
        target_link_libraries(hook_engine_thread_snapshot_tests PRIVATE psapi)
        target_compile_definitions(hook_engine_thread_snapshot_tests PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
        set_tests_properties(hook_engine_thread_snapshot_tests PROPERTIES TIMEOUT 15)

        # Execute the same production detour installer with optimized x86
        # callbacks (dirty EAX / AL bool, rel32 relocation, stdcall registers,
        # stack and x87). The Release Win32 CI lane uses /O2 and NDEBUG.
        openshim_add_test(inline_detour_abi_win32_tests STD 20 SOURCES
            inline_detour_abi_win32_tests.cpp
            ../src/engine/hook_engine.cpp
            ../src/engine/build_overlay.cpp
            ../src/engine/resolve_table.cpp
            ../src/patches/hook_patch_helpers.cpp
            ../src/engine/x86_length.cpp
        )
        target_link_libraries(inline_detour_abi_win32_tests PRIVATE psapi)
        target_compile_definitions(inline_detour_abi_win32_tests PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
        set_tests_properties(inline_detour_abi_win32_tests PROPERTIES TIMEOUT 15)
    endif()
    # file_io_hooks.cpp (included directly by the test) is the runtime half of
    # the file-I/O seam, so the bootstrap half has to be linked with it. Note
    # game_log_path.cpp is deliberately NOT linked: the test supplies its own
    # GetGameLogPath stub, which keeps it from creating a real logs directory.
    add_executable(editor_save_dialog_win32_tests
        editor_save_dialog_win32_tests.cpp
        ../src/patches/trn_codec.cpp
        ../src/patches/terrain_atlas_rect_repair.cpp
        ../src/engine/bootstrap_file_io.cpp
        ../src/engine/early_addresses.cpp)
    target_include_directories(editor_save_dialog_win32_tests PRIVATE ../include)
    target_compile_features(editor_save_dialog_win32_tests PRIVATE cxx_std_20)
    target_compile_definitions(editor_save_dialog_win32_tests PRIVATE _CRT_SECURE_NO_WARNINGS)
    target_compile_options(editor_save_dialog_win32_tests PRIVATE /W4 /WX)
    target_link_libraries(editor_save_dialog_win32_tests PRIVATE user32)
    add_test(NAME editor_save_dialog_win32_tests COMMAND editor_save_dialog_win32_tests)
endif()

if(WIN32 AND MSVC)
    # The shared import-table and COM-vtable patchers. The IAT cases patch this
    # executable's own GetTickCount import and call through it.
    add_executable(hook_patch_win32_tests hook_patch_win32_tests.cpp)
    target_include_directories(hook_patch_win32_tests PRIVATE ../include)
    target_compile_features(hook_patch_win32_tests PRIVATE cxx_std_20)
    target_compile_options(hook_patch_win32_tests PRIVATE /W4 /WX)
    add_test(NAME hook_patch_win32_tests COMMAND hook_patch_win32_tests)
endif()

openshim_add_test(numeric_locale_compat_tests STD 20 SOURCES
    numeric_locale_compat_tests.cpp
    ../src/patches/numeric_locale_compat.cpp
)

openshim_add_test(bzn_numeric_compat_tests STD 20 SOURCES
    bzn_numeric_compat_tests.cpp
    ../src/patches/bzn_numeric_compat.cpp
)

add_executable(native_ui_validation_tests
    native_ui_validation_tests.cpp
)

openshim_add_test(enhanced_light_selection_tests STD 20 SOURCES
    enhanced_light_selection_tests.cpp
    ../src/engine/enhanced_light_selection.cpp
)

openshim_add_test(gpu_skinning_hlsl_tests STD 14 SOURCES
    gpu_skinning_hlsl_tests.cpp
    ../src/engine/gpu_skinning_hlsl.cpp
)

add_executable(enhanced_light_selection_bench
    enhanced_light_selection_bench.cpp
    ../src/engine/enhanced_light_selection.cpp
)

openshim_add_test(weapon_convergence_tests STD 20 SOURCES
    weapon_convergence_tests.cpp
)

openshim_add_test(weapon_presentation_tests STD 20 SOURCES
    weapon_presentation_tests.cpp
    ../src/patches/weapon_presentation.cpp
)

openshim_add_test(weapon_presentation_native_policy_tests STD 20 SOURCES
    weapon_presentation_native_policy_tests.cpp
    ../src/patches/weapon_presentation.cpp
)

openshim_add_test(pilot_fp_presentation_policy_tests STD 20 SOURCES
    pilot_fp_presentation_policy_tests.cpp
)

openshim_add_test(pilot_fp_motion_policy_tests STD 20 SOURCES
    pilot_fp_motion_policy_tests.cpp
)

if(WIN32 AND MSVC AND CMAKE_SIZEOF_VOID_P EQUAL 4)
    openshim_add_test(weapon_presentation_bridges_win32_tests STD 20 SOURCES
        weapon_presentation_bridges_win32_tests.cpp
        ../src/patches/weapon_presentation_call_bridges.cpp
    )
endif()

openshim_add_test(tracked_vehicle_physics_tests STD 17 SOURCES tracked_vehicle_physics_tests.cpp)
openshim_add_test(tracked_vehicle_treads_tests STD 17 SOURCES tracked_vehicle_treads_tests.cpp)
openshim_add_test(tracked_vehicle_turret_tests STD 17 SOURCES tracked_vehicle_turret_tests.cpp)
openshim_add_test(tracked_vehicle_net_tests STD 17 SOURCES tracked_vehicle_net_tests.cpp)
openshim_add_test(turret_remote_aim_tests STD 17 SOURCES turret_remote_aim_tests.cpp)
openshim_add_test(walker_free_head_math_tests STD 17 SOURCES walker_free_head_math_tests.cpp)
openshim_add_test(mru_class_policy_tests STD 14 SOURCES mru_class_policy_tests.cpp)
openshim_add_test(convoy_class_policy_tests STD 17 SOURCES convoy_class_policy_tests.cpp)
openshim_add_test(cloak_class_policy_tests STD 17 SOURCES cloak_class_policy_tests.cpp)
openshim_add_test(service_depot_policy_tests STD 17 SOURCES service_depot_policy_tests.cpp)
openshim_add_test(techbuilding_policy_tests STD 17 SOURCES techbuilding_policy_tests.cpp)
openshim_add_test(service_pod_policy_tests STD 17 SOURCES service_pod_policy_tests.cpp)
openshim_add_test(global_cr_assets_policy_tests STD 17 SOURCES global_cr_assets_policy_tests.cpp)

openshim_add_test(headlight_falloff_tests STD 20 SOURCES
    headlight_falloff_tests.cpp
)

# Built as C++14: the reorder core and the output-cap header are shared with
# translation units that must stay C++14-compatible.
openshim_add_test(net_reorder_core_tests STD 14 SOURCES
    net_reorder_core_tests.cpp
)

openshim_add_test(diagnostic_output_cap_tests STD 14 SOURCES
    diagnostic_output_cap_tests.cpp
)

openshim_add_test(sun_baseline_tests STD 20 SOURCES
    sun_baseline_tests.cpp
)

add_executable(shadow_far_distance_tests
    shadow_far_distance_tests.cpp
)

openshim_add_test(fog_distance_cull_tests STD 20 SOURCES
    fog_distance_cull_tests.cpp
)

openshim_add_test(animation_rate_lod_tests STD 20 SOURCES
    animation_rate_lod_tests.cpp
)

openshim_add_test(battle_render_pass_opt_tests STD 20 SOURCES
    battle_render_pass_opt_tests.cpp
)

openshim_add_test(own_death_pieces_policy_tests STD 17 SOURCES own_death_pieces_policy_tests.cpp)

openshim_add_test(chunk_batch_invalidation_tests STD 20 SOURCES
    chunk_batch_invalidation_tests.cpp
)

openshim_add_test(sun_flash_tests STD 20 SOURCES
    sun_flash_tests.cpp
)

openshim_add_test(lobby_openshim_marker_tests STD 17 SOURCES lobby_openshim_marker_tests.cpp)

openshim_add_test(lobby_team_commands_tests STD 17 SOURCES
    lobby_team_commands_tests.cpp
)

openshim_add_test(screen_flash_tests STD 20 SOURCES
    screen_flash_tests.cpp
)

openshim_add_test(env_switch_table_tests STD 20 SOURCES
    env_switch_table_tests.cpp
)

openshim_add_test(terrain_semantic_tests STD 20 SOURCES
    terrain_semantic_tests.cpp
    ../src/patches/terrain_semantic.cpp
)
openshim_add_test(terrain_hd_material_tests STD 20 SOURCES
    terrain_hd_material_tests.cpp
)

# These three used to run only from scripts/run_*_tests.ps1, which no CI lane
# calls (audit P2-7).
openshim_add_test(backend_selection_tests STD 20 SOURCES
    backend_selection_tests.cpp
    ../src/engine/backend_selection.cpp
)

openshim_add_test(ui_decor_tests STD 20 SOURCES
    ui_decor_tests.cpp
    ../src/engine/ui_decor.cpp
)

openshim_add_test(ogre_profiler_algorithms_tests STD 17 SOURCES
    ogre_profiler_algorithms_tests.cpp
)

openshim_add_test(mesh_impact_geometry_tests STD 17 SOURCES mesh_impact_geometry_tests.cpp)
openshim_add_test(dynamic_geometry_batching_tests STD 17 SOURCES
    dynamic_geometry_batching_tests.cpp
)

openshim_add_test(deferred_modable_policy_tests STD 17 SOURCES
    deferred_modable_policy_tests.cpp
)

openshim_add_test(armory_repair_pick_tests STD 17 SOURCES
    armory_repair_pick_tests.cpp
)

openshim_add_test(remote_building_health_tests STD 17 SOURCES
    remote_building_health_tests.cpp
)

openshim_add_test(bool_token_tests STD 20 SOURCES
    bool_token_tests.cpp
)

openshim_add_test(bzrnet_nickname_policy_tests STD 17 SOURCES
    bzrnet_nickname_policy_tests.cpp
)

openshim_add_test(global_turbo_mode_tests STD 17 SOURCES
    global_turbo_mode_tests.cpp
)

openshim_add_test(shield_push_mode_tests STD 17 SOURCES
    shield_push_mode_tests.cpp
)

openshim_add_test(matchmaking_server_tests STD 17 SOURCES
    matchmaking_server_tests.cpp
)

openshim_add_test(text_entry_input_filter_tests STD 17 SOURCES
    text_entry_input_filter_tests.cpp
)

openshim_add_test(dns_family_policy_tests STD 17 SOURCES
    dns_family_policy_tests.cpp
)

openshim_add_test(map_filter_extras_tests STD 14 SOURCES
    map_filter_extras_tests.cpp
)

openshim_add_test(map_letter_jump_policy_tests STD 14 SOURCES
    map_letter_jump_policy_tests.cpp
)

openshim_add_test(lua_formation_fix_tests STD 14 SOURCES
    lua_formation_fix_tests.cpp
)

openshim_add_test(lua_getindependence_guard_tests STD 14 SOURCES
    lua_getindependence_guard_tests.cpp
)

openshim_add_test(lua_api_guards_tests STD 14 SOURCES
    lua_api_guards_tests.cpp
)

openshim_add_test(objective_cap_guard_tests STD 14 SOURCES
    objective_cap_guard_tests.cpp
)

openshim_add_test(handle_sequence_check_tests STD 14 SOURCES
    handle_sequence_check_tests.cpp
)
target_compile_definitions(handle_sequence_check_tests PRIVATE
    BZR_PATCHES_JSON="${CMAKE_CURRENT_SOURCE_DIR}/../scripts/patches.json")

openshim_add_test(legacy_cliff_avoidance_tests STD 14 SOURCES
    legacy_cliff_avoidance_tests.cpp
)

openshim_add_test(anchor_drag_guard_tests STD 14 SOURCES
    anchor_drag_guard_tests.cpp
)

openshim_add_test(terrain_zone_guard_tests STD 14 SOURCES
    terrain_zone_guard_tests.cpp
)

openshim_add_test(nan_transform_guard_tests STD 14 SOURCES
    nan_transform_guard_tests.cpp
)

openshim_add_test(odf_blank_number_tests STD 14 SOURCES
    odf_blank_number_tests.cpp
)
openshim_add_test(odf_unused_labels_tests STD 17 SOURCES odf_unused_labels_tests.cpp)

openshim_add_test(render_sync_guard_tests STD 14 SOURCES
    render_sync_guard_tests.cpp
)

openshim_add_test(failed_mesh_retry_policy_tests STD 17 SOURCES
    failed_mesh_retry_policy_tests.cpp
)

openshim_add_test(give_weapon_selected_guard_tests STD 14 SOURCES
    give_weapon_selected_guard_tests.cpp
)

openshim_add_test(build_menu_team_color_tests STD 14 SOURCES
    build_menu_team_color_tests.cpp
)

openshim_add_test(sniper_kill_credit_tests STD 14 SOURCES
    sniper_kill_credit_tests.cpp
)

openshim_add_test(lua_send_length_tests STD 14 SOURCES
    lua_send_length_tests.cpp
)

openshim_add_test(objective_objects_fix_tests STD 14 SOURCES
    objective_objects_fix_tests.cpp
)

openshim_add_test(lua_api_fixes_tests STD 14 SOURCES
    lua_api_fixes_tests.cpp
)

openshim_add_test(lua_handle_sync_tests STD 14 SOURCES
    lua_handle_sync_tests.cpp
)

openshim_add_test(splinter_payload_local_tests STD 14 SOURCES
    splinter_payload_local_tests.cpp
)

openshim_add_test(memory_access_tests STD 20 SOURCES
    memory_access_tests.cpp
)

if(WIN32 AND MSVC)
    openshim_add_test(chunk_bridge_probe_tests STD 20 SOURCES
        chunk_bridge_probe_tests.cpp
    )
endif()

openshim_add_test(stable_id_list_tests STD 20 SOURCES
    stable_id_list_tests.cpp
)

# steam_ban_list.h reads bans.cfg through Win32 file attributes.
if(WIN32)
    openshim_add_test(steam_ban_list_tests STD 20 SOURCES
        steam_ban_list_tests.cpp
    )
endif()

openshim_add_test(terrain_tile_blend_tests STD 20 SOURCES
    terrain_tile_blend_tests.cpp
)

openshim_add_test(planet_environment_tests STD 17 SOURCES
    planet_environment_tests.cpp
)

openshim_add_test(terrain_proxy_backend_gate_tests STD 20 SOURCES
    terrain_proxy_backend_gate_tests.cpp
)

openshim_add_test(terrain_atlas_rect_repair_tests STD 20 SOURCES
    terrain_atlas_rect_repair_tests.cpp
    ../src/patches/terrain_atlas_rect_repair.cpp
)

# Which patches.json entries apply to the running exe build. Pure nlohmann.
add_executable(build_overlay_tests
    build_overlay_tests.cpp
    ../src/engine/build_overlay.cpp
)
target_include_directories(build_overlay_tests PRIVATE ../include ../third_party)
target_compile_definitions(build_overlay_tests PRIVATE
    BZR_PATCHES_JSON="${CMAKE_CURRENT_SOURCE_DIR}/../scripts/patches.json")
target_compile_features(build_overlay_tests PRIVATE cxx_std_20)
if(MSVC)
    target_compile_options(build_overlay_tests PRIVATE /W4 /WX)
else()
    target_compile_options(build_overlay_tests PRIVATE -Wall -Wextra -Werror)
endif()
add_test(NAME build_overlay_tests COMMAND build_overlay_tests)

# The one "may literal-address code run" query (reference_build.h): base,
# overlay and unknown builds, and the single SHA-256 definition.
add_executable(reference_build_tests
    reference_build_tests.cpp
    ../src/engine/build_overlay.cpp
)
target_include_directories(reference_build_tests PRIVATE ../include ../third_party)
target_compile_definitions(reference_build_tests PRIVATE
    BZR_PATCHES_JSON="${CMAKE_CURRENT_SOURCE_DIR}/../scripts/patches.json")
target_compile_features(reference_build_tests PRIVATE cxx_std_20)
if(MSVC)
    target_compile_options(reference_build_tests PRIVATE /W4 /WX)
else()
    target_compile_options(reference_build_tests PRIVATE -Wall -Wextra -Werror)
endif()
add_test(NAME reference_build_tests COMMAND reference_build_tests)

# Early-address INI: parsing and guard matching (pure half of early_addresses.h),
# and the shipped scripts/early_addresses.ini against patches.json's early rows.
add_executable(early_addresses_tests
    early_addresses_tests.cpp
)
target_include_directories(early_addresses_tests PRIVATE ../include ../third_party)
target_compile_definitions(early_addresses_tests PRIVATE
    BZR_PATCHES_JSON="${CMAKE_CURRENT_SOURCE_DIR}/../scripts/patches.json"
    BZR_EARLY_INI="${CMAKE_CURRENT_SOURCE_DIR}/../scripts/early_addresses.ini")
target_compile_features(early_addresses_tests PRIVATE cxx_std_20)
if(MSVC)
    target_compile_options(early_addresses_tests PRIVATE /W4 /WX)
else()
    target_compile_options(early_addresses_tests PRIVATE -Wall -Wextra -Werror)
endif()
add_test(NAME early_addresses_tests COMMAND early_addresses_tests)

add_executable(resolve_table_tests
    resolve_table_tests.cpp
    ../src/engine/resolve_table.cpp
)

# Pins the GameObject/Ordnance field offsets that the runtime hooks read. Pure
# header constants, so it needs no engine code and runs on the Linux host lane.
openshim_add_test(object_layout_tests STD 20 SOURCES
    object_layout_tests.cpp
)

# Cross-checks that a patch is registered in every place it has to be. Pure
# text over the repository's own sources, so it needs no engine code.
add_executable(patch_registration_tests
    patch_registration_tests.cpp
)
target_include_directories(patch_registration_tests PRIVATE ../include)
target_compile_features(patch_registration_tests PRIVATE cxx_std_20)
target_compile_definitions(patch_registration_tests PRIVATE
    BZR_PATCHES_JSON="${CMAKE_CURRENT_SOURCE_DIR}/../scripts/patches.json"
    BZR_PATCHES_H="${CMAKE_CURRENT_SOURCE_DIR}/../include/patches.h"
    BZR_SRC_DIR="${CMAKE_CURRENT_SOURCE_DIR}/../src")

# Pins the x86-32 length decoder that InstallInlineDetour32 uses to refuse
# steals that split an instruction. Pure byte tables, no engine code.
openshim_add_test(x86_length_tests STD 20 SOURCES
    x86_length_tests.cpp
    ../src/engine/x86_length.cpp
)

openshim_add_test(openshim_update_manifest_tests STD 20 SOURCES
    openshim_update_manifest_tests.cpp
    ../src/patches/openshim_update_manifest.cpp
)
openshim_add_test(openshim_asset_sets_tests STD 20 SOURCES
    openshim_asset_sets_tests.cpp
    ../src/patches/openshim_asset_sets.cpp
)
openshim_add_test(upload_wrapper_ship_policy_tests STD 17 SOURCES upload_wrapper_ship_policy_tests.cpp)
target_compile_definitions(upload_wrapper_ship_policy_tests PRIVATE
    OPENSHIM_WRAPPER_SH="${CMAKE_CURRENT_SOURCE_DIR}/../upload/openshim_wrap.sh")
openshim_add_test(openshim_update_support_tests STD 20 SOURCES
    openshim_update_support_tests.cpp
    ../src/patches/openshim_update_support.cpp
)
openshim_add_test(openshim_auto_update_tests STD 20 SOURCES
    openshim_auto_update_tests.cpp
    ../src/patches/openshim_auto_update.cpp
)

# Steam launcher skip proxy (Launcher\d3d9.dll): the gates and argv parsing.
openshim_add_test(launcher_proxy_logic_tests STD 17 SOURCES launcher_proxy_logic_tests.cpp)

# The OPENSHIM_*/BZR_* environment redirect: which openshim.ini key each
# legacy name reads, how values are normalised, and the INI-before-launch-
# environment order (audit P2-7). The Win32 readers stay in
# openshim_env_config.cpp; this links only the decision half.
openshim_add_test(openshim_env_mapping_tests STD 20 SOURCES
    openshim_env_mapping_tests.cpp
    ../src/patches/openshim_env_mapping.cpp
)

# Options > Controls: which input.map line a keyboard rebind changes. Header only.
openshim_add_test(input_map_rebind_policy_tests STD 20 SOURCES input_map_rebind_policy_tests.cpp)

# [Fixes] AsciiSavePrecision: the replacement save formats round-trip every
# float and double through the stock "%g"/"%lg" readers. Header only.
openshim_add_test(ascii_save_precision_tests STD 20 SOURCES
    ascii_save_precision_tests.cpp
)

# The non-throwing scripts/patches.json readers the patch thread relies on.
# Pure nlohmann over the document, so it runs on the Linux host lane, and it
# walks the shipped patches.json to prove the readers accept every entry.
# resolve_table.cpp supplies the IDA pattern parser the fallback-site checks
# feed with the shipped patterns.
add_executable(patch_config_parse_tests
    patch_config_parse_tests.cpp
    ../src/engine/patch_config_parse.cpp
    ../src/engine/resolve_table.cpp
)
target_include_directories(patch_config_parse_tests PRIVATE ../include)
target_compile_features(patch_config_parse_tests PRIVATE cxx_std_20)
target_compile_definitions(patch_config_parse_tests PRIVATE
    BZR_PATCHES_JSON="${CMAKE_CURRENT_SOURCE_DIR}/../scripts/patches.json")

openshim_add_test(background_run_policy_tests STD 20 SOURCES
    background_run_policy_tests.cpp
)

openshim_add_test(stock_log_repeat_policy_tests STD 17 SOURCES
    stock_log_repeat_policy_tests.cpp
)

openshim_add_test(soak_telemetry_policy_tests STD 17 SOURCES
    soak_telemetry_policy_tests.cpp
)

# [Diagnostics] FpTrapLog: pure mask/decode/table logic, and the Win32 x86
# recovery proven against the real OS (unmask, trap, recover, continue).
openshim_add_test(fp_trap_log_policy_tests STD 17 SOURCES
    fp_trap_log_policy_tests.cpp
)
if(WIN32 AND MSVC AND CMAKE_SIZEOF_VOID_P EQUAL 4)
    openshim_add_test(fp_trap_recovery_win32_tests STD 17 SOURCES
        fp_trap_recovery_win32_tests.cpp
    )
    target_compile_definitions(fp_trap_recovery_win32_tests PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
    set_tests_properties(fp_trap_recovery_win32_tests PROPERTIES TIMEOUT 15)
endif()

# The mode-transition stress driver's plan-file parser (header-only).
openshim_add_test(mode_stress_plan_tests STD 17 SOURCES
    mode_stress_plan_tests.cpp
)

openshim_add_test(producer_rally_policy_tests STD 20 SOURCES
    producer_rally_policy_tests.cpp
)

openshim_add_test(rally_save_policy_tests STD 20 SOURCES
    rally_save_policy_tests.cpp
)

openshim_add_test(auto_group_policy_tests STD 20 SOURCES
    auto_group_policy_tests.cpp
)

openshim_add_test(ai_order_guards_policy_tests STD 20 SOURCES
    ai_order_guards_policy_tests.cpp
)

openshim_add_test(group_strip_policy_tests STD 20 SOURCES
    group_strip_policy_tests.cpp
)

openshim_add_test(offense_overflow_policy_tests STD 20 SOURCES
    offense_overflow_policy_tests.cpp
)

openshim_add_test(bz2_control_scheme_policy_tests STD 20 SOURCES
    bz2_control_scheme_policy_tests.cpp
)

openshim_add_test(rts_commands_policy_tests STD 20 SOURCES
    rts_commands_policy_tests.cpp
)

openshim_add_test(stock_bug_fix_policy_tests STD 20 SOURCES
    stock_bug_fix_policy_tests.cpp
)

openshim_add_test(hunt_slot_guard_policy_tests STD 20 SOURCES
    hunt_slot_guard_policy_tests.cpp
)

openshim_add_test(save_side_data_policy_tests STD 20 SOURCES
    save_side_data_policy_tests.cpp
)

openshim_add_test(service_pod_wait_policy_tests STD 20 SOURCES
    service_pod_wait_policy_tests.cpp
)

openshim_add_test(producer_badges_policy_tests STD 20 SOURCES
    producer_badges_policy_tests.cpp
)

openshim_add_test(quicksave_key_policy_tests STD 20 SOURCES
    quicksave_key_policy_tests.cpp
)

openshim_add_test(game_speed_policy_tests STD 20 SOURCES
    game_speed_policy_tests.cpp
)

openshim_add_test(frame_limiter_policy_tests STD 20 SOURCES
    frame_limiter_policy_tests.cpp
)

openshim_add_test(hud_visibility_policy_tests STD 20 SOURCES
    hud_visibility_policy_tests.cpp
)

openshim_add_test(intro_cockpit_policy_tests STD 20 SOURCES
    intro_cockpit_policy_tests.cpp
)

openshim_add_test(intro_radar_grid_policy_tests STD 20 SOURCES
    intro_radar_grid_policy_tests.cpp
)

openshim_add_test(photo_mode_tests STD 20 SOURCES
    photo_mode_tests.cpp
)

openshim_add_test(never_activate_policy_tests STD 20 SOURCES
    never_activate_policy_tests.cpp
)

openshim_add_test(ai_range_policy_tests STD 20 SOURCES
    ai_range_policy_tests.cpp
)

openshim_add_test(ai_stranded_credit_policy_tests STD 20 SOURCES
    ai_stranded_credit_policy_tests.cpp
)

openshim_add_test(skirmish_policy_tests STD 17 SOURCES
    skirmish_policy_tests.cpp
)

openshim_add_test(tug_pickup_policy_tests STD 17 SOURCES
    tug_pickup_policy_tests.cpp
)

openshim_add_test(pilot_fps_aim_policy_tests STD 17 SOURCES
    pilot_fps_aim_policy_tests.cpp
)

openshim_add_test(person_velocity_clamp_tests STD 17 SOURCES
    person_velocity_clamp_tests.cpp
)

openshim_add_test(powerup_ai_name_tests STD 17 SOURCES
    powerup_ai_name_tests.cpp
)

openshim_add_test(log_rate_limit_tests STD 17 SOURCES
    log_rate_limit_tests.cpp
)

openshim_add_test(os_version_handshake_policy_tests STD 20 SOURCES
    os_version_handshake_policy_tests.cpp
)

openshim_add_test(scavenger_process_guard_tests STD 20 SOURCES
    scavenger_process_guard_tests.cpp
)

openshim_add_test(lcbench_safety_policy_tests STD 20 SOURCES
    lcbench_safety_policy_tests.cpp
)

openshim_add_test(script_crash_guard_policy_tests STD 14 SOURCES
    script_crash_guard_policy_tests.cpp
)

openshim_add_test(openshim_event_ring_tests STD 17 SOURCES
    openshim_event_ring_tests.cpp
)

openshim_add_test(path_spawn_load_init_tests STD 14 SOURCES
    path_spawn_load_init_tests.cpp
)

openshim_add_test(autosave_gate_tests STD 20 SOURCES
    autosave_gate_tests.cpp
)

openshim_add_test(save_set_aside_tests STD 17 SOURCES
    save_set_aside_tests.cpp
)

openshim_add_test(session_gate_policy_tests STD 17 SOURCES
    session_gate_policy_tests.cpp
)

openshim_add_test(daywrecker_defence_policy_tests STD 17 SOURCES
    daywrecker_defence_policy_tests.cpp
)

openshim_add_test(daywrecker_spawn_policy_tests STD 17 SOURCES
    daywrecker_spawn_policy_tests.cpp
)

openshim_add_test(machinegun_cannon_params_policy_tests STD 17 SOURCES
    machinegun_cannon_params_policy_tests.cpp
)

openshim_add_test(autosave_notice_layout_tests STD 20 SOURCES
    autosave_notice_layout_tests.cpp
)

openshim_add_test(career_accuracy_policy_tests STD 17 SOURCES career_accuracy_policy_tests.cpp)

openshim_add_test(career_kill_class_tests STD 17 SOURCES
    career_kill_class_tests.cpp
)

openshim_add_test(kill_ticker_policy_tests STD 17 SOURCES
    kill_ticker_policy_tests.cpp
)

openshim_add_test(offline_display_message_tests STD 17 SOURCES
    offline_display_message_tests.cpp
)

openshim_add_test(subtitles_policy_tests STD 17 SOURCES
    subtitles_policy_tests.cpp
)
target_compile_definitions(subtitles_policy_tests PRIVATE
    OPENSHIM_SUBTITLE_TABLE="${CMAKE_CURRENT_SOURCE_DIR}/../resources/subtitles/stock_voice_lines.txt")

openshim_add_test(fps_overlay_policy_tests STD 17 SOURCES
    fps_overlay_policy_tests.cpp
)

openshim_add_test(discord_presence_policy_tests STD 17 SOURCES
    discord_presence_policy_tests.cpp
)

openshim_add_test(native_save_flag_tests STD 20 SOURCES
    native_save_flag_tests.cpp
)

openshim_add_test(render_profile_tests STD 20 SOURCES
    render_profile_tests.cpp
    ../src/engine/render_profile.cpp
)

openshim_add_test(request_apply_tracker_tests STD 20 SOURCES
    request_apply_tracker_tests.cpp
)

openshim_add_test(render_profile_resources_tests STD 20 SOURCES
    render_profile_resources_tests.cpp
    ../src/engine/render_profile_resources.cpp
)

add_executable(dx11_legacy_material_compat_tests
    dx11_legacy_material_compat_tests.cpp
    ../src/engine/dx11_legacy_material_compat.cpp
)

openshim_add_test(openshim_assets_tests STD 20 SOURCES
    openshim_assets_tests.cpp
    ../src/engine/openshim_assets.cpp
    ../src/engine/render_profile_resources.cpp
    ../src/engine/shim_log_sink.cpp
    ../src/engine/shim_log_client.cpp
    ../src/engine/game_log_path.cpp
)

target_compile_features(native_ui_validation_tests PRIVATE cxx_std_20)
target_include_directories(enhanced_light_selection_bench PRIVATE ../include)
target_compile_features(enhanced_light_selection_bench PRIVATE cxx_std_20)
target_include_directories(shadow_far_distance_tests PRIVATE ../include)
target_compile_features(shadow_far_distance_tests PRIVATE cxx_std_20)
target_include_directories(resolve_table_tests PRIVATE ../include ../third_party)
target_compile_features(resolve_table_tests PRIVATE cxx_std_20)
# Point the test at the patches.json the game will actually load, so the
# migrated signatures are checked against the shipped artifact and not only
# against a copy embedded in the test.
target_compile_definitions(resolve_table_tests PRIVATE
    BZR_PATCHES_JSON="${CMAKE_CURRENT_SOURCE_DIR}/../scripts/patches.json")

if(MSVC)
    target_compile_options(native_ui_validation_tests PRIVATE /W4 /WX)
    target_compile_options(enhanced_light_selection_bench PRIVATE /W4 /WX)
    target_compile_options(shadow_far_distance_tests PRIVATE /W4 /WX)
    target_compile_options(resolve_table_tests PRIVATE /W4 /WX)
    target_compile_options(patch_registration_tests PRIVATE /W4 /WX)
else()
    target_compile_options(native_ui_validation_tests PRIVATE -Wall -Wextra -Werror)
    target_compile_options(enhanced_light_selection_bench PRIVATE -Wall -Wextra -Werror)
    target_compile_options(resolve_table_tests PRIVATE -Wall -Wextra -Werror)
    target_compile_options(patch_registration_tests PRIVATE -Wall -Wextra -Werror)
endif()

add_test(NAME shadow_far_distance_tests COMMAND shadow_far_distance_tests)
add_test(NAME native_ui_validation_tests COMMAND native_ui_validation_tests)
add_test(NAME resolve_table_tests COMMAND resolve_table_tests)
add_test(NAME patch_registration_tests COMMAND patch_registration_tests)
add_test(NAME patch_config_parse_tests COMMAND patch_config_parse_tests)

target_include_directories(dx11_legacy_material_compat_tests PRIVATE ../include)
target_compile_features(dx11_legacy_material_compat_tests PRIVATE cxx_std_20)
target_compile_definitions(dx11_legacy_material_compat_tests PRIVATE
    _CRT_SECURE_NO_WARNINGS
    BZR_FIXEDFUNC_PROGRAM="${CMAKE_CURRENT_SOURCE_DIR}/../resources/renderer/enhanced/openshim_dx11_fixedfunc.program"
    BZR_FIXEDFUNC_HLSL="${CMAKE_CURRENT_SOURCE_DIR}/../resources/renderer/enhanced/openshim_dx11_fixedfunc-sm4.hlsl")

if(MSVC)
    target_compile_options(dx11_legacy_material_compat_tests PRIVATE /W4 /WX)
else()
    target_compile_options(dx11_legacy_material_compat_tests PRIVATE -Wall -Wextra -Werror)
endif()

add_test(NAME dx11_legacy_material_compat_tests COMMAND dx11_legacy_material_compat_tests)

# DX11 draw-time shaderless guard bookkeeping (header-only policy).
openshim_add_test(dx11_draw_guard_policy_tests STD 17 SOURCES dx11_draw_guard_policy_tests.cpp)

# Render-queue scene-mutation drain gate (header-only policy).
openshim_add_test(scene_mutation_drain_policy_tests STD 17 SOURCES scene_mutation_drain_policy_tests.cpp)

# [Graphics] HdrOutput, HDR10 display output on DX11 (#1481): parsers, display
# decisions, PQ and Rec.2020 math, the highlight curve, and the present pass's
# HLSL against the HDR pipeline's tonemap it repeats (read from the source).
openshim_add_test(dx11_hdr_output_policy_tests STD 17 SOURCES dx11_hdr_output_policy_tests.cpp)
target_compile_definitions(dx11_hdr_output_policy_tests PRIVATE
    OPENSHIM_HDR_PIPELINE_SOURCE="${CMAKE_CURRENT_SOURCE_DIR}/../src/patches/dx11_hdr_pipeline.cpp")

# CLI parser parity defect model (PR #69). This test is engine-independent:
# it models Redux's strtok comma defect and the pristine-snapshot repair
# without linking any engine patch implementation. Its primary compatibility
# target is the canonical "-shellmap:216,178" form; equals/quoted/whitespace
# tolerant forms are exercised as optional OpenShim extensions, not as proven
# 1.5 parity, per the RE report's evidence grading.
add_executable(cli_parser_tests
    cli_parser_tests.cpp
)
target_compile_features(cli_parser_tests PRIVATE cxx_std_20)
if(MSVC)
    target_compile_options(cli_parser_tests PRIVATE /W4 /WX)
else()
    target_compile_options(cli_parser_tests PRIVATE -Wall -Wextra -Werror)
endif()
add_test(NAME cli_parser_tests COMMAND cli_parser_tests)

openshim_add_test(player_kill_trace_tests STD 20 SOURCES
    player_kill_trace_tests.cpp
)

openshim_add_test(fog_wake_tests STD 20 SOURCES
    fog_wake_tests.cpp
    ../src/engine/fog_wake.cpp
)

openshim_add_test(fog_wake_runtime_tests STD 20 SOURCES
    fog_wake_runtime_tests.cpp
    ../src/engine/fog_wake_runtime.cpp
    ../src/engine/fog_wake.cpp
)

openshim_add_test(fog_wake_trail_tests STD 20 SOURCES
    fog_wake_trail_tests.cpp
    ../src/engine/fog_wake_runtime.cpp
    ../src/engine/fog_wake.cpp
)

openshim_add_test(odf_compat_tests STD 20 SOURCES
    odf_compat_tests.cpp
    ../src/patches/odf_compat.cpp
)

openshim_add_test(odf_search_path_tests STD 20 SOURCES
    odf_search_path_tests.cpp
)

openshim_add_test(enhanced_resource_bootstrap_tests STD 20 SOURCES
    enhanced_resource_bootstrap_tests.cpp
    ../src/engine/enhanced_resource_bootstrap.cpp
)

openshim_add_test(script_scheme_prune_tests STD 17 SOURCES
    script_scheme_prune_tests.cpp
)
target_compile_definitions(script_scheme_prune_tests PRIVATE
    OPENSHIM_ENHANCED_PAYLOAD_DIR="${CMAKE_CURRENT_SOURCE_DIR}/../resources/renderer/enhanced")

openshim_add_test(stock_enhanced_base_redirect_tests STD 17 SOURCES
    stock_enhanced_base_redirect_tests.cpp
)
target_compile_definitions(stock_enhanced_base_redirect_tests PRIVATE
    OPENSHIM_ENHANCED_PAYLOAD_DIR="${CMAKE_CURRENT_SOURCE_DIR}/../resources/renderer/enhanced")

# Regression: the ODF item-hook trampoline must relocate whole instructions.
# Relocating five bytes split `mov eax,[ebp+8]` and made the trampoline eat its
# own return jump, which broke every engine item read and stopped the game
# loading any mission. Header-only and engine-free, so it runs anywhere.
openshim_add_test(odf_item_prologue_tests STD 20 SOURCES
    odf_item_prologue_tests.cpp
)

# Lock arithmetic of the ODF item detours against a fake engine (audit P1-7):
# a cached UseItem hit must still reach the engine, so the one-for-one
# UnlockItem forwards never drive its lock count below zero, and every holder
# served while a feature is armed has a record to release. Windows-only: the
# detours are __cdecl over SEH-guarded engine calls.
if(WIN32 AND MSVC)
    add_executable(odf_item_hooks_tests
        odf_item_hooks_tests.cpp
        ../src/patches/odf_item_hooks.cpp
        ../src/patches/map_folder_items.cpp
        ../src/patches/odf_compat.cpp
        ../src/engine/shim_log_sink.cpp
        ../src/engine/shim_log_client.cpp)
    target_include_directories(odf_item_hooks_tests PRIVATE ../include)
    target_compile_features(odf_item_hooks_tests PRIVATE cxx_std_20)
    target_compile_definitions(odf_item_hooks_tests PRIVATE _CRT_SECURE_NO_WARNINGS)
    target_compile_options(odf_item_hooks_tests PRIVATE /W4 /WX)
    add_test(NAME odf_item_hooks_tests COMMAND odf_item_hooks_tests)
endif()
# Render-effect intent (the EXU-facing renderer boundary). Engine-independent
# by construction: the whole requested/supported/effective decision lives in
# src/engine/render_effect_intent.cpp with no Windows, D3D11 or Ogre in it, and
# the test drives it through a fake provider.
# The published SDK export contract. Pure text over the repository, so it runs
# on the Linux lane: winmm.def, the generated thunk list, and the recorded
# export baseline of a shipped winmm.dll must all agree.
add_executable(openshim_sdk_export_contract_tests
    openshim_sdk_export_contract_tests.cpp
)
target_compile_features(openshim_sdk_export_contract_tests PRIVATE cxx_std_20)
target_compile_definitions(openshim_sdk_export_contract_tests PRIVATE
    BZR_WINMM_DEF="${CMAKE_CURRENT_SOURCE_DIR}/../src/winmm.def"
    BZR_SDK_EXPORTS_INC="${CMAKE_CURRENT_SOURCE_DIR}/../include/openshim_sdk_exports.inc"
    BZR_EXPORT_BASELINE="${CMAKE_CURRENT_SOURCE_DIR}/winmm_export_baseline.txt")
if(MSVC)
    target_compile_options(openshim_sdk_export_contract_tests PRIVATE /W4 /WX)
else()
    target_compile_options(openshim_sdk_export_contract_tests PRIVATE -Wall -Wextra -Werror)
endif()
add_test(NAME openshim_sdk_export_contract_tests COMMAND openshim_sdk_export_contract_tests)

# Runtime behaviour of the generated export thunks. Windows-only: it links the
# real thunks, which are Win32 calling conventions over Win32 types.
if(WIN32 AND MSVC)
    add_executable(openshim_sdk_thunk_tests
        openshim_sdk_thunk_tests.cpp
        ../src/engine/openshim_sdk_thunks.cpp
        ../src/engine/openshim_sdk_bridge.cpp
        ../src/engine/shim_log_sink.cpp
    ../src/engine/shim_log_client.cpp
        ../src/engine/game_log_path.cpp)
    target_include_directories(openshim_sdk_thunk_tests PRIVATE ../include ../third_party)
    target_compile_features(openshim_sdk_thunk_tests PRIVATE cxx_std_20)
    # BZRO_API must be dllexport here, matching how the shim builds these
    # translation units; otherwise the namespaced thunks are declared
    # dllimport and defined locally.
    target_compile_definitions(openshim_sdk_thunk_tests PRIVATE
        BZROPENSHIM_EXPORTS _CRT_SECURE_NO_WARNINGS)
    target_compile_options(openshim_sdk_thunk_tests PRIVATE /W4 /WX)
    add_test(NAME openshim_sdk_thunk_tests COMMAND openshim_sdk_thunk_tests)
endif()

# The SDK record copy honours the caller's declared capacity (audit P1-8):
# pollEvent and captureDeveloperSnapshot must never write past the record the
# caller's header defined and must say how much they filled. Pins the v2
# layouts (120 / 96 bytes). Windows-only because include/BZROpenShim.h
# carries __declspec.
if(WIN32 AND MSVC)
    add_executable(openshim_sdk_record_copy_tests
        openshim_sdk_record_copy_tests.cpp)
    target_include_directories(openshim_sdk_record_copy_tests PRIVATE ../include)
    target_compile_features(openshim_sdk_record_copy_tests PRIVATE cxx_std_20)
    target_compile_definitions(openshim_sdk_record_copy_tests PRIVATE _CRT_SECURE_NO_WARNINGS)
    target_compile_options(openshim_sdk_record_copy_tests PRIVATE /W4 /WX)
    add_test(NAME openshim_sdk_record_copy_tests COMMAND openshim_sdk_record_copy_tests)
endif()

# The bootstrap file-I/O seam, end to end and offline. Patches the test's own
# import table with the real wrappers, then drives the lifecycle the game will
# see: opens with no provider installed, then the same opens once OpenShim's
# policy is in place. Windows-only -- it is Win32 import tables and handles.
if(WIN32 AND MSVC)
    add_executable(bootstrap_file_io_tests
        bootstrap_file_io_tests.cpp
        ../src/engine/bootstrap_file_io.cpp
        ../src/engine/early_addresses.cpp
        ../src/engine/game_log_path.cpp)
    target_include_directories(bootstrap_file_io_tests PRIVATE ../include)
    target_compile_features(bootstrap_file_io_tests PRIVATE cxx_std_20)
    target_compile_definitions(bootstrap_file_io_tests PRIVATE _CRT_SECURE_NO_WARNINGS)
    target_compile_options(bootstrap_file_io_tests PRIVATE /W4 /WX)
    add_test(NAME bootstrap_file_io_tests COMMAND bootstrap_file_io_tests)
endif()

# Layout migration rules (header-only, Win32 file APIs).
if(WIN32 AND MSVC)
    add_executable(layout_migration_tests layout_migration_tests.cpp)
    target_include_directories(layout_migration_tests PRIVATE ../include)
    target_compile_features(layout_migration_tests PRIVATE cxx_std_20)
    target_compile_definitions(layout_migration_tests PRIVATE _CRT_SECURE_NO_WARNINGS)
    target_compile_options(layout_migration_tests PRIVATE /W4 /WX)
    add_test(NAME layout_migration_tests COMMAND layout_migration_tests)
endif()

# The bootstrap startup renderer seam with nothing else alive. This is the
# case the renderer split exists for: the decision must be complete before the
# intercepted ConfigFile::load returns, so "a plugin will supply it later" is
# not an option. Windows-only: Win32 file APIs and the real transport.
if(WIN32 AND MSVC)
    add_executable(startup_backend_seam_tests
        startup_backend_seam_tests.cpp
        ../src/engine/startup_backend_seam.cpp
        ../src/engine/early_addresses.cpp
        ../src/engine/startup_seam_wire.cpp
        ../src/engine/backend_selection.cpp
        ../src/engine/render_profile.cpp
        ../src/engine/shim_log_sink.cpp
    ../src/engine/shim_log_client.cpp
        ../src/engine/game_log_path.cpp)
    target_include_directories(startup_backend_seam_tests PRIVATE ../include)
    target_compile_features(startup_backend_seam_tests PRIVATE cxx_std_20)
    target_compile_definitions(startup_backend_seam_tests PRIVATE _CRT_SECURE_NO_WARNINGS)
    target_compile_options(startup_backend_seam_tests PRIVATE /W4 /WX)
    add_test(NAME startup_backend_seam_tests COMMAND startup_backend_seam_tests)
endif()

# The private bootstrap service table and the two bridges over it. After the
# DLL split these are the only calls from the plugin back into winmm.dll.
if(WIN32 AND MSVC)
    add_executable(openshim_bootstrap_api_tests
        openshim_bootstrap_api_tests.cpp
        ../src/engine/openshim_bootstrap_api.cpp
        ../src/engine/startup_backend_seam.cpp
        ../src/engine/early_addresses.cpp
        ../src/engine/startup_seam_wire.cpp
        ../src/engine/bootstrap_file_io.cpp
        ../src/engine/openshim_sdk_bridge.cpp
        ../src/patches/cli_multiparam_parser.cpp
        ../src/engine/backend_selection.cpp
        ../src/engine/render_profile.cpp
        ../src/engine/shim_log_sink.cpp
        ../src/engine/shim_log_client.cpp
        ../src/engine/game_log_path.cpp)
    target_include_directories(openshim_bootstrap_api_tests PRIVATE ../include)
    target_compile_features(openshim_bootstrap_api_tests PRIVATE cxx_std_20)
    target_compile_definitions(openshim_bootstrap_api_tests PRIVATE _CRT_SECURE_NO_WARNINGS)
    target_compile_options(openshim_bootstrap_api_tests PRIVATE /W4 /WX)
    # cli_multiparam_parser reads the executable's version resource.
    target_link_libraries(openshim_bootstrap_api_tests PRIVATE version)
    add_test(NAME openshim_bootstrap_api_tests COMMAND openshim_bootstrap_api_tests)
endif()

openshim_add_test(render_effect_intent_tests STD 20 SOURCES
    render_effect_intent_tests.cpp
    ../src/engine/render_effect_intent.cpp
)

# Scene-depth qualification bookkeeping (Phase A of the DX11 scene-depth
# work). The hooks live in src/patches/dx11_scene_depth.cpp and need D3D11;
# the part that decides whether a COM address seen before is the same depth
# surface or a recycled allocation does not, so it lives in src/engine and
# runs on the host lane.
openshim_add_test(scene_depth_facts_tests STD 20 SOURCES
    scene_depth_facts_tests.cpp
    ../src/engine/scene_depth_facts.cpp
)

# The frustum-cull / restored-bounds table (audit P1-3): an entry leaves when
# its mesh is destroyed, a reused address with a different identity starts
# over, and deletion is backward-shift so probe chains and headroom survive.
# Header-only and engine-free, so it runs on both lanes.
openshim_add_test(remembered_mesh_bounds_table_tests STD 20 SOURCES
    remembered_mesh_bounds_table_tests.cpp
)

# Shared BZR document pin. Docs/BZR_LUA_AGENT_REFERENCE.md and
# Docs/BZR_PLATFORM_COMPATIBILITY.md must stay byte-identical across
# ExtraUtilities, OpenShim, Campaign Reimagined and bzfile; this fails when the
# local copies drift from the hashes every repository pins. A CMake script, so
# it runs on both CI lanes without a compiler or extra interpreter.
add_test(NAME shared_bzr_docs_check
    COMMAND ${CMAKE_COMMAND} -DREPO_ROOT=${CMAKE_CURRENT_SOURCE_DIR}/..
            -P ${CMAKE_CURRENT_SOURCE_DIR}/shared_bzr_docs_check.cmake
)

# Native meter geometry/provider before build-specific hook qualification.
openshim_add_test(native_hud_layout_tests STD 20 SOURCES
    native_hud_layout_tests.cpp
    ../src/engine/native_hud_layout.cpp
    ../src/patches/native_hud_runtime.cpp
)

if(WIN32 AND MSVC)
    # geometry_contact_test.cpp reads 32-bit engine struct fields at 4-byte-spaced
    # offsets (+0x7c/+0x80/+0x84, +0x9c/+0xa0), where 8-byte x64 pointers overlap.
    if(CMAKE_SIZEOF_VOID_P EQUAL 4)
        openshim_add_test(geometry_contact_lifetime_tests STD 20 SOURCES
            geometry_contact_lifetime_tests.cpp
        )
    endif()
    openshim_add_test(live_reticle_team_tests STD 20 SOURCES
        live_reticle_team_tests.cpp
    )
endif()

openshim_add_test(network_traffic_tests STD 17 SOURCES network_traffic_tests.cpp)

# Host benchmark for runtime chunk/gib generation vs the on-disk cache. Built
# with the suite but deliberately not a ctest test; run it by hand on a Release
# build: native_chunk_bench [--csv f] [--tmp dir] <asset dir>...
add_executable(native_chunk_bench
    native_chunk_bench.cpp
    ../src/patches/native_chunk_mesh.cpp
    ../src/patches/native_chunk_cache.cpp
    ../src/patches/gib_flesh_texture.cpp
)
target_include_directories(native_chunk_bench PRIVATE ../include)
target_compile_features(native_chunk_bench PRIVATE cxx_std_20)
target_compile_definitions(native_chunk_bench PRIVATE OPENSHIM_NATIVE_CHUNK_PHASES=1)
if(MSVC)
    target_compile_options(native_chunk_bench PRIVATE /W4 /WX)
else()
    target_compile_options(native_chunk_bench PRIVATE -Wall -Wextra -Werror)
endif()

openshim_add_test(menu_theme_policy_tests STD 17 SOURCES menu_theme_policy_tests.cpp)
openshim_add_test(resolution_list_policy_tests STD 17 SOURCES resolution_list_policy_tests.cpp)

openshim_add_test(steam_launcher_argument_tests STD 17 SOURCES steam_launcher_argument_tests.cpp)

openshim_add_test(shell_casing_policy_tests STD 20 SOURCES shell_casing_policy_tests.cpp)
openshim_add_test(shell_casing_finish_tests STD 20 SOURCES shell_casing_finish_tests.cpp)
openshim_add_test(rally_beacon_assets_tests STD 20 SOURCES
    rally_beacon_assets_tests.cpp
    ../src/patches/native_chunk_mesh.cpp
    ../src/patches/native_chunk_cache.cpp
    ../src/patches/gib_flesh_texture.cpp
)
openshim_add_test(laser_sight_policy_tests STD 20 SOURCES laser_sight_policy_tests.cpp)
openshim_add_test(rts_markers_policy_tests STD 20 SOURCES rts_markers_policy_tests.cpp)
openshim_add_test(rts_range_rings_policy_tests STD 20 SOURCES rts_range_rings_policy_tests.cpp)
openshim_add_test(rts_radar_pings_policy_tests STD 20 SOURCES rts_radar_pings_policy_tests.cpp)
openshim_add_test(rts_placement_policy_tests STD 20 SOURCES rts_placement_policy_tests.cpp)
openshim_add_test(rts_order_queue_policy_tests STD 20 SOURCES rts_order_queue_policy_tests.cpp)
openshim_add_test(rts_build_queue_policy_tests STD 20 SOURCES rts_build_queue_policy_tests.cpp)
openshim_add_test(unit_loadouts_policy_tests STD 20 SOURCES unit_loadouts_policy_tests.cpp)
openshim_add_test(german_text_fixes_policy_tests STD 20 SOURCES german_text_fixes_policy_tests.cpp)
openshim_add_test(crash_dump_retention_tests STD 14 SOURCES crash_dump_retention_tests.cpp)
openshim_add_test(crash_av_classify_tests STD 14 SOURCES crash_av_classify_tests.cpp)
openshim_add_test(crash_fatal_codes_tests STD 14 SOURCES crash_fatal_codes_tests.cpp)
openshim_add_test(crash_filter_chain_tests STD 17 SOURCES crash_filter_chain_tests.cpp)
openshim_add_test(crash_cxx_exception_tests STD 17 SOURCES crash_cxx_exception_tests.cpp)
openshim_add_test(music_resampler_tests STD 17 SOURCES music_resampler_tests.cpp)
openshim_add_test(music_refill_policy_tests STD 17 SOURCES music_refill_policy_tests.cpp)
openshim_add_test(music_restore_buffer_policy_tests STD 17 SOURCES music_restore_buffer_policy_tests.cpp)
openshim_add_test(audio_output_policy_tests STD 17 SOURCES audio_output_policy_tests.cpp)
openshim_add_test(bzrnet_json_utf8_policy_tests STD 17 SOURCES bzrnet_json_utf8_policy_tests.cpp)
openshim_add_test(startup_preflight_policy_tests STD 17 SOURCES startup_preflight_policy_tests.cpp)
openshim_add_test(ui_controller_policy_tests STD 17 SOURCES ui_controller_policy_tests.cpp)
openshim_add_test(mission_controller_policy_tests STD 17 SOURCES mission_controller_policy_tests.cpp)
openshim_add_test(controller_rumble_policy_tests STD 17 SOURCES controller_rumble_policy_tests.cpp)
openshim_add_test(tro_parity_tests STD 17 SOURCES tro_parity_tests.cpp)
openshim_add_test(benchmark_mode_tests STD 17 SOURCES benchmark_mode_tests.cpp)
openshim_add_test(game_state_broadcast_policy_tests STD 17 SOURCES game_state_broadcast_policy_tests.cpp)
openshim_add_test(sun_watch_log_tests STD 17 SOURCES sun_watch_log_tests.cpp)
openshim_add_test(private_chat_bounds_tests STD 17 SOURCES private_chat_bounds_tests.cpp)
openshim_add_test(legacy_hud_radar_retry_tests STD 17 SOURCES legacy_hud_radar_retry_tests.cpp)
