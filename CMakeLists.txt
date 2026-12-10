cmake_minimum_required(VERSION 3.24)

# The hand-written scripts (README "Building", sdk/luau/build.cmd, sdk/runtime/loader/build.cmd)
# build optimised code with the static CRT; default to the same unless the caller chooses.
if(NOT DEFINED CMAKE_BUILD_TYPE AND NOT DEFINED CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type (the scripts build optimised code)")
endif()
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>" CACHE STRING "CRT (scripts use /MT)")

project(gta6mod_sdk LANGUAGES C CXX)

set(CMAKE_C_STANDARD 11)
set(CMAKE_CXX_STANDARD 17)

option(G6_WITH_LUAU "Build the Luau host (fetches Luau from GitHub at configure time)" OFF)
set(G6_LUAU_TAG "0.650" CACHE STRING "Luau git tag to fetch (verify it exists before configuring)")
option(G6_LUAU_ANALYZE "With G6_WITH_LUAU: build luau-analyze from the same Luau source and add the luau_analyze test" ON)

enable_testing()

# Our own code builds with /W4 /WX, like the scripts.
function(g6_strict target)
  if(MSVC)
    target_compile_options(${target} PRIVATE /W4 /WX)
  else()
    target_compile_options(${target} PRIVATE -Wall -Wextra -Werror)
  endif()
endfunction()

# ---------------------------------------------------------------- mock runtime
add_library(gta6mod_mock SHARED runtime/src/mock_backend.c)
target_include_directories(gta6mod_mock PUBLIC include)
target_compile_definitions(gta6mod_mock PRIVATE G6_BUILDING_RUNTIME=1)
if(WIN32)   # mod settings in the mock: the runtime's settings core (C++, Win32 file calls)
  target_sources(gta6mod_mock PRIVATE runtime/src/settings_core.cpp runtime/src/mock_settings.cpp)
  target_compile_definitions(gta6mod_mock PRIVATE G6_MOCK_SETTINGS=1 WIN32_LEAN_AND_MEAN NOMINMAX UNICODE _UNICODE)
  set_target_properties(gta6mod_mock PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON)
endif()
g6_strict(gta6mod_mock)

# smoke test of the generated C bindings against the mock DLL
add_executable(g6_natives_c_check tests/c/natives_check.c)
set_target_properties(g6_natives_c_check PROPERTIES OUTPUT_NAME natives_check)
target_link_libraries(g6_natives_c_check PRIVATE gta6mod_mock)
g6_strict(g6_natives_c_check)
add_test(NAME natives_check COMMAND g6_natives_c_check)

# the input layer of the C ABI (API 0.5) against the mock DLL, the simulated LarpCity page included (sdk/docs/input.md)
add_executable(g6_input_check tests/c/input_check.c)
set_target_properties(g6_input_check PROPERTIES OUTPUT_NAME input_check)
target_link_libraries(g6_input_check PRIVATE gta6mod_mock)
g6_strict(g6_input_check)
add_test(NAME input_check COMMAND g6_input_check)

# vehicle state and drivetrain of the C ABI (API 0.6) against the mock car, API 0.5 compatibility both ways (sdk/docs/vehicle.md)
add_executable(g6_vehicle_check tests/c/vehicle_check.c)
set_target_properties(g6_vehicle_check PROPERTIES OUTPUT_NAME vehicle_check)
target_link_libraries(g6_vehicle_check PRIVATE gta6mod_mock)
g6_strict(g6_vehicle_check)
add_test(NAME vehicle_check COMMAND g6_vehicle_check)

add_executable(g6_inventory_check tests/c/inventory_check.c)
set_target_properties(g6_inventory_check PROPERTIES OUTPUT_NAME inventory_check)
target_link_libraries(g6_inventory_check PRIVATE gta6mod_mock)
g6_strict(g6_inventory_check)
add_test(NAME inventory_check COMMAND g6_inventory_check)
# the game's UI apps of the C ABI (API 0.10) against the mock registry, gates and compatibility (sdk/docs/ui_apps.md)
add_executable(g6_ui_apps_check tests/c/ui_apps_check.c)
set_target_properties(g6_ui_apps_check PROPERTIES OUTPUT_NAME ui_apps_check)
target_link_libraries(g6_ui_apps_check PRIVATE gta6mod_mock)
g6_strict(g6_ui_apps_check)
add_test(NAME ui_apps_check COMMAND g6_ui_apps_check)

# the draw layer (API 0.7): the shared engine and GDI text, built as C and as C++ (sdk/docs/draw.md)
if(WIN32)
  add_executable(g6_draw_engine_test tests/c/draw_engine_test.c)
  set_target_properties(g6_draw_engine_test PROPERTIES OUTPUT_NAME draw_engine_test)
  target_include_directories(g6_draw_engine_test PRIVATE include runtime/src)
  g6_strict(g6_draw_engine_test)
  add_test(NAME draw_engine_test COMMAND g6_draw_engine_test)
  add_executable(g6_draw_engine_test_cpp tests/c/draw_engine_test_cpp.cpp)   # the same test, compiled as C++20
  set_target_properties(g6_draw_engine_test_cpp PROPERTIES OUTPUT_NAME draw_engine_test_cpp CXX_STANDARD 20)
  target_include_directories(g6_draw_engine_test_cpp PRIVATE include runtime/src)
  add_test(NAME draw_engine_test_cpp COMMAND g6_draw_engine_test_cpp)
  # gta6mod/menu.hpp against the mock: scripted keys, real input and draw engines, the draw transcript
  add_executable(g6_menu_mock_test tests/c/menu_mock_test.cpp)
  set_target_properties(g6_menu_mock_test PROPERTIES OUTPUT_NAME menu_mock_test CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON)
  target_link_libraries(g6_menu_mock_test PRIVATE gta6mod_mock)
  g6_strict(g6_menu_mock_test)
  add_test(NAME menu_mock_test COMMAND g6_menu_mock_test)
  # the native_menu example rebuilt on gta6mod/menu.hpp: its draw log is the one the Luau and Python menus must equal
  add_executable(g6_menu_draw_log tests/c/menu_draw_log.cpp runtime/src/mock_world.cpp)
  set_target_properties(g6_menu_draw_log PROPERTIES OUTPUT_NAME menu_draw_log CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON)
  target_include_directories(g6_menu_draw_log PRIVATE runtime/src)
  target_compile_definitions(g6_menu_draw_log PRIVATE _CRT_SECURE_NO_WARNINGS)
  target_link_libraries(g6_menu_draw_log PRIVATE gta6mod_mock)
  g6_strict(g6_menu_draw_log)
  add_test(NAME menu_draw_log COMMAND g6_menu_draw_log "${CMAKE_CURRENT_SOURCE_DIR}/tests/draw/native_menu.draw.txt")
  # gta6mod/datastore.h (G-121): the header compiled as C and run against the mock world's DATABINDING store
  add_executable(g6_datastore_check tests/c/datastore_check.cpp tests/c/datastore_check_c.c runtime/src/mock_world.cpp)
  set_target_properties(g6_datastore_check PROPERTIES OUTPUT_NAME datastore_check CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON)
  target_include_directories(g6_datastore_check PRIVATE runtime/src)
  target_compile_definitions(g6_datastore_check PRIVATE _CRT_SECURE_NO_WARNINGS)
  target_link_libraries(g6_datastore_check PRIVATE gta6mod_mock)
  g6_strict(g6_datastore_check)
  add_test(NAME datastore_check COMMAND g6_datastore_check)
endif()

# generated control-action header: constants vs g6_joaat, the index table, C and C++ linkage
add_executable(g6_controls_check tests/c/controls_check.c tests/c/controls_check_cpp.cpp)
set_target_properties(g6_controls_check PROPERTIES OUTPUT_NAME controls_check)
target_include_directories(g6_controls_check PRIVATE include)
g6_strict(g6_controls_check)
add_test(NAME controls_check COMMAND g6_controls_check)

# compile-only check of the generated C++ headers (patterns, layouts, invoker), like `clang-cl /c`
add_library(g6_headers_check OBJECT tests/c/headers_check.cpp)
target_include_directories(g6_headers_check PRIVATE include)
g6_strict(g6_headers_check)

# ---------------------------------------------------------------- Luau host
if(G6_WITH_LUAU)
  include(FetchContent)
  # Reuse the checkout sdk/luau/build.cmd makes (same tag) instead of downloading a second copy.
  # An explicit -DFETCHCONTENT_SOURCE_DIR_LUAU=<dir> still wins.
  set(_g6_luau_local "${CMAKE_CURRENT_SOURCE_DIR}/build/_deps/luau-${G6_LUAU_TAG}")
  if(NOT FETCHCONTENT_SOURCE_DIR_LUAU AND EXISTS "${_g6_luau_local}/VM/include/lua.h")
    set(FETCHCONTENT_SOURCE_DIR_LUAU "${_g6_luau_local}")
  endif()
  if(FETCHCONTENT_SOURCE_DIR_LUAU)
    message(STATUS "Luau ${G6_LUAU_TAG}: using local source ${FETCHCONTENT_SOURCE_DIR_LUAU}")
  endif()
  FetchContent_Declare(luau
    GIT_REPOSITORY https://github.com/luau-lang/luau.git
    GIT_TAG        ${G6_LUAU_TAG}
    GIT_SHALLOW    TRUE)
  # The CLI targets are only declared here; EXCLUDE_FROM_ALL below builds just luau-analyze (if wanted).
  set(LUAU_BUILD_CLI ${G6_LUAU_ANALYZE} CACHE BOOL "" FORCE)
  set(LUAU_BUILD_TESTS OFF CACHE BOOL "" FORCE)
  # Luau 0.650 declares cmake_minimum_required(VERSION 3.0): CMake 4 rejects it without this, and
  # 3.10 (not 3.5) also avoids the "compatibility with CMake < 3.10" deprecation warning.
  set(CMAKE_POLICY_VERSION_MINIMUM 3.10)
  FetchContent_MakeAvailable(luau)
  unset(CMAKE_POLICY_VERSION_MINIMUM)
  # Build only the Luau libraries our targets link (Ast, Compiler, VM and their deps).
  set_property(DIRECTORY "${luau_SOURCE_DIR}" PROPERTY EXCLUDE_FROM_ALL TRUE)
  # Upstream warning level, as build.cmd compiles Luau (/W3, not escalated).
  if(MSVC)
    foreach(_t Luau.Ast Luau.Compiler Luau.VM Luau.CLI.lib)
      if(TARGET ${_t})
        target_compile_options(${_t} PRIVATE /W3)
      endif()
    endforeach()
  endif()

  add_library(g6_luau STATIC luau/host/g6_luau.cpp)
  set_target_properties(g6_luau PROPERTIES OUTPUT_NAME g6_luau_host)  # g6_luau.lib is the plugin's import lib
  target_include_directories(g6_luau PUBLIC include luau/host)
  target_compile_definitions(g6_luau PRIVATE _CRT_SECURE_NO_WARNINGS)
  target_link_libraries(g6_luau PUBLIC Luau.VM Luau.Compiler)
  g6_strict(g6_luau)

  # plugin DLL loaded by the in-game runtime (talks only through g6_host_api)
  add_library(g6_luau_plugin SHARED luau/host/g6_luau_plugin.cpp)
  set_target_properties(g6_luau_plugin PROPERTIES OUTPUT_NAME g6_luau)
  target_compile_definitions(g6_luau_plugin PRIVATE _CRT_SECURE_NO_WARNINGS)
  target_link_libraries(g6_luau_plugin PRIVATE g6_luau)
  g6_strict(g6_luau_plugin)

  # offline runner, linked against gta6mod_mock.dll like build.cmd
  add_executable(g6_luau_runner luau/host/g6_luau_runner.cpp runtime/src/mock_world.cpp)
  target_include_directories(g6_luau_runner PRIVATE runtime/src)
  target_compile_definitions(g6_luau_runner PRIVATE _CRT_SECURE_NO_WARNINGS)
  target_link_libraries(g6_luau_runner PRIVATE g6_luau gta6mod_mock)
  g6_strict(g6_luau_runner)

  # loads g6_luau.dll through g6_plugin_query/load/unload against the mock host
  add_executable(g6_luau_plugin_check luau/tests/plugin_check.cpp)
  set_target_properties(g6_luau_plugin_check PROPERTIES OUTPUT_NAME plugin_check)
  target_compile_definitions(g6_luau_plugin_check PRIVATE _CRT_SECURE_NO_WARNINGS)
  target_link_libraries(g6_luau_plugin_check PRIVATE gta6mod_mock)
  add_dependencies(g6_luau_plugin_check g6_luau_plugin)
  g6_strict(g6_luau_plugin_check)

  # the same runs as `sdk\luau\build.cmd test`
  set(_g6_luau_lib "${CMAKE_CURRENT_SOURCE_DIR}/luau/lib")
  add_test(NAME luau_spawn_car
           COMMAND g6_luau_runner "${_g6_luau_lib}" "${CMAKE_CURRENT_SOURCE_DIR}/luau/examples/spawn_car/init.luau"
                   5000 --press INPUT_CONTEXT@1008)
  # script-layer examples: scenario flags and expected log lines from sdk/docs/script_layer.md
  add_test(NAME luau_example_god_mode
           COMMAND g6_luau_runner "${_g6_luau_lib}" "${CMAKE_CURRENT_SOURCE_DIR}/luau/examples/god_mode/init.luau"
                   4000 --damage 50@496 --press INPUT_DETONATE@1008 --damage 50@2000 --press INPUT_DETONATE@3008 --damage 30@3504 --expect-clean --expect-log "god mode ON" --expect-log "god mode OFF")
  add_test(NAME luau_example_never_wanted
           COMMAND g6_luau_runner "${_g6_luau_lib}" "${CMAKE_CURRENT_SOURCE_DIR}/luau/examples/never_wanted/init.luau"
                   4000 --press INPUT_VEH_HEADLIGHT@496 --wanted 3@1504 --press INPUT_VEH_HEADLIGHT@3008 --expect-clean --expect-log "never wanted ON (max wanted level was 5)" --expect-log "cleared wanted level 3" --expect-log "never wanted OFF (max wanted level restored to 5)")
  add_test(NAME luau_example_waypoint_teleport
           COMMAND g6_luau_runner "${_g6_luau_lib}" "${CMAKE_CURRENT_SOURCE_DIR}/luau/examples/waypoint_teleport/init.luau"
                   3000 --press INPUT_VEH_DUCK@496 --waypoint 250,-400,0@1008 --press INPUT_VEH_DUCK@1504 --expect-clean --expect-log "no waypoint set" --expect-log "teleported to 250.0 -400.0 13.0")
  add_test(NAME luau_example_vehicle_spawner
           COMMAND g6_luau_runner "${_g6_luau_lib}" "${CMAKE_CURRENT_SOURCE_DIR}/luau/examples/vehicle_spawner/init.luau"
                   3000 --press INPUT_CONTEXT_SECONDARY@496 --damage 150@2000 --expect-clean --expect-log "spawned enduro and seated the player" --expect-log "repaired vehicle (850 -> 1000)")
  add_test(NAME luau_example_manual_shift_input
           COMMAND g6_luau_runner "${_g6_luau_lib}" "${CMAKE_CURRENT_SOURCE_DIR}/luau/examples/manual_shift_input/init.luau"
                   3500 --press PAD_RB@496 --press KEY_2@1008 --press PAD_LB@1504 --press KEY_1@2000 --press PAD_A@2496+300 --focus 0@3008 --press PAD_RB@3104 --focus 1@3200 --expect-clean --expect-log "input: claiming unavailable (no LarpCity input page)" --expect-log "gear up: N -> 1" --expect-log "gear up: 1 -> 2" --expect-log "gear down: 2 -> 1" --expect-log "gear down: 1 -> N" --expect-log "clutch in (1.00)" --expect-log "clutch out after 304 ms" --expect-log-count "gear up:" 2)
  add_test(NAME luau_example_drivetrain_probe
           COMMAND g6_luau_runner "${_g6_luau_lib}" "${CMAKE_CURRENT_SOURCE_DIR}/luau/examples/drivetrain_probe/init.luau"
                   7000 --vehicle passenger@496 --vehicle driver@1008 --pedal 0.5@1008 --vehicle exit@6496 --expect-clean --expect-log "waiting: on foot" --expect-log "waiting: passenger" --expect-log "driving: gear 1, 802 rpm (idle 802, limit 6494), 6 forward gears" --expect-log "control shake 0 120 ms frequency 128" --expect-log "holding gear 2 for 3000 ms" --expect-log "gear 2 released: in gear 2," --expect-log "clutch open" --expect-log "revved to " --expect-log "probe done" --expect-log-count "waiting: on foot" 2)
  add_test(NAME luau_example_balances
           COMMAND g6_luau_runner "${_g6_luau_lib}" "${CMAKE_CURRENT_SOURCE_DIR}/luau/examples/balances/init.luau"
                   1000 --vehicle driver@0 --expect-clean --expect-log "inventory 0xC0000001: cash 1500, stash 250, 545AA73A 10000, 3CC9BCDC 0, 060676CB 0, total 11750" --expect-log "owned cars: 2" --expect-log "  vehicle id 101, item 0x4D4F434C, not in an estate" --expect-log "  vehicle id 102, item 0x4D4F434D, estate 0x1001, car slot 0x2001" --expect-log "this car: not an owned car; can store: yes")
  add_test(NAME luau_vehicle
           COMMAND g6_luau_runner "${_g6_luau_lib}" "${CMAKE_CURRENT_SOURCE_DIR}/luau/tests/scenarios/vehicle.luau"
                   4000 --vehicle driver@96 --pedal 1@96 --pause 1@2000 --pause 0@2496 --vehicle passenger@2800 --vehicle driver@3008 --vehicle exit@3504 --expect-clean --expect-log "PASS vehicle")
  add_test(NAME luau_example_phone_log
           COMMAND g6_luau_runner "${_g6_luau_lib}" "${CMAKE_CURRENT_SOURCE_DIR}/luau/examples/phone_log/init.luau"
                   2500 --phone open@496 --phone contacts_main@1008 --phone phone_app_camera@1504 --phone close@2000 --expect-clean --expect-log "ui apps: read yes, launch yes, close yes; phone registered (why ok)" --expect-log "phone opened on cellphone" --expect-log "phone screen cellphone -> contacts_main" --expect-log "phone screen contacts_main -> phone_app_camera" --expect-log "phone closed (last screen phone_app_camera)")
  add_test(NAME luau_phone
           COMMAND g6_luau_runner "${_g6_luau_lib}" "${CMAKE_CURRENT_SOURCE_DIR}/luau/tests/scenarios/phone.luau"
                   1200 --phone open@96 --phone contacts_main@208 --phone 0x4AA67983@304 --phone close@400 --expect-clean --expect-log "PASS phone")
  add_test(NAME luau_input_page
           COMMAND g6_luau_runner "${_g6_luau_lib}" "${CMAKE_CURRENT_SOURCE_DIR}/luau/tests/scenarios/input_page.luau"
                   2000 --larp-page 1@0 --press PAD_RB@496+200 --axis PAD_LT=0:1@1008+160 --press PAD_X@1504 --expect-clean --expect-log "PASS input_page")
  add_test(NAME luau_input_keymap
           COMMAND g6_luau_runner "${_g6_luau_lib}" "${CMAKE_CURRENT_SOURCE_DIR}/luau/tests/scenarios/input_keymap.luau"
                   1000 --larp-page 2@0 --press KEY_G@496 --expect-clean --expect-log "PASS input_keymap")
  add_test(NAME luau_example_time_control
           COMMAND g6_luau_runner "${_g6_luau_lib}" "${CMAKE_CURRENT_SOURCE_DIR}/luau/examples/time_control/init.luau"
                   3000 --press INPUT_MULTIPLAYER_INFO@496 --press INPUT_MULTIPLAYER_INFO@1008 --press INPUT_SPECIAL_ABILITY@1504 --press INPUT_MULTIPLAYER_INFO@1600+1200 --expect-clean --expect-log "time scale 0.50" --expect-log "time scale 0.20" --expect-log "clock 13:00" --expect-log "time scale reset to 1.00")
  add_test(NAME luau_example_objective_overlay
           COMMAND g6_luau_runner "${_g6_luau_lib}" "${CMAKE_CURRENT_SOURCE_DIR}/luau/examples/objective_overlay/init.luau"
                   2000 --press INPUT_CONTEXT@496 --expect-clean --expect-log "objective set" --expect-log "objective displayed" --expect-log "objective gone" --expect-log "objective shown: Reach the marker (1000 ms)" --expect-log "draw rect 0.500 0.080 0.320 0.050 heading 0.0 rgba 0 0 0 160 p0 -1" --expect-log "objective cleared")
  # race building blocks (sdk/docs/race.md): the example as on the mocks, then as in game (only the mod's opt-in to
  # observed natives), the stop event in the middle of a race, and the opt-in rules
  add_test(NAME luau_example_street_race
           COMMAND g6_luau_runner "${_g6_luau_lib}" "${CMAKE_CURRENT_SOURCE_DIR}/luau/examples/street_race/init.luau"
                   40000 --press INPUT_CONTEXT@496 --expect-clean --expect-log "route 31 points, 300 m" --expect-log "ai3 lap 1 in 12960 ms" --expect-log "ai3 finished 1 at 24960 ms" --expect-log "ai1 finished 3 at 30416 ms" --expect-log "you did not finish" --expect-log "standings: ai3, ai2, ai1, you" --expect-log-count "checkpoint " 18 --expect-log "blip 1 removed")
  add_test(NAME luau_example_street_race_strict
           COMMAND g6_luau_runner "${_g6_luau_lib}" "${CMAKE_CURRENT_SOURCE_DIR}/luau/examples/street_race/init.luau"
                   40000 --strict-status --press INPUT_CONTEXT@496 --expect-clean --expect-log "route 31 points, 300 m" --expect-log "ai3 lap 1 in 12960 ms" --expect-log "ai3 finished 1 at 24960 ms" --expect-log "ai1 finished 3 at 30416 ms" --expect-log "you did not finish" --expect-log "standings: ai3, ai2, ai1, you" --expect-log-count "checkpoint " 18 --expect-log "blip 1 removed")
  add_test(NAME luau_stop_event_street_race
           COMMAND g6_luau_runner "${_g6_luau_lib}" "${CMAKE_CURRENT_SOURCE_DIR}/luau/examples/street_race/init.luau"
                   12000 --press INPUT_CONTEXT@496 --strict-status --unload-at 8000 --expect-clean --expect-live 0 --expect-log "drive tasks cleared 0x2113" --expect-log "blip 1 removed")
  add_test(NAME luau_scenario_race_optin
           COMMAND g6_luau_runner "${_g6_luau_lib}" "${CMAKE_CURRENT_SOURCE_DIR}/luau/tests/scenarios/race_optin.luau"
                   500 --strict-status --expect-clean --expect-log "PASS race_optin")
  add_test(NAME luau_example_trainer_menu
           COMMAND g6_luau_runner "${_g6_luau_lib}" "${CMAKE_CURRENT_SOURCE_DIR}/luau/examples/trainer_menu/init.luau"
                   3000 --damage 30@240 --ui-click "God mode@496" --damage 50@1008 --ui-click "Never wanted@1504" --wanted 3@2000 --ui-click Heal@2496 --expect-clean --expect-log "god mode ON" --expect-log "never wanted ON (max wanted level was 5)" --expect-log "cleared wanted level 3" --expect-log "healed" --expect-ui "text Player: -1000.0 -2000.0 15.0" --expect-ui "checkbox God mode = 1"
                   --expect-ui-log "${CMAKE_CURRENT_SOURCE_DIR}/tests/ui/trainer_menu.ui.txt")
  add_test(NAME luau_example_hud_gauge
           COMMAND g6_luau_runner "${_g6_luau_lib}" "${CMAKE_CURRENT_SOURCE_DIR}/luau/examples/hud_gauge/init.luau"
                   1000 --ui-menu 0@0 --expect-clean
                   --expect-ui-log "${CMAKE_CURRENT_SOURCE_DIR}/tests/ui/hud_gauge.ui.txt")
  add_test(NAME luau_scenario_ui_widgets
           COMMAND g6_luau_runner "${_g6_luau_lib}" "${CMAKE_CURRENT_SOURCE_DIR}/luau/tests/scenarios/ui_widgets.luau"
                   1500 --ui-click Heal@96 --ui-click "God mode@96" --ui-set Wanted=4@96 --ui-set Speed=2.5@96 --ui-set Name=Jason@96 --ui-set Weather=Fog@96 --ui-click Advanced@96 --ui-click Second@96 --ui-set Tint=0.1,0.2,0.3,0.4@96 --ui-menu 0@496 --ui-menu 1@800 --expect-clean --expect-ui "checkbox God mode = 1" --expect-ui "tab_item Second (selected)" --expect-log "PASS ui_widgets"
                   --expect-ui-log "${CMAKE_CURRENT_SOURCE_DIR}/tests/ui/ui_widgets.ui.txt")
  add_test(NAME luau_scenario_objective
           COMMAND g6_luau_runner "${_g6_luau_lib}" "${CMAKE_CURRENT_SOURCE_DIR}/luau/tests/scenarios/objective.luau"
                   1500 --expect-clean --expect-log "busyspinner: Saving..." --expect-log "objective shown: Lose the cops (500 ms)" --expect-log "objective shown: Second (-1 ms)" --expect-log "objective cleared" --expect-log "PASS objective")
  add_test(NAME luau_scenario_ui_feedback
           COMMAND g6_luau_runner "${_g6_luau_lib}" "${CMAKE_CURRENT_SOURCE_DIR}/luau/tests/scenarios/ui_feedback.luau"
                   800 --expect-clean --expect-log "busyspinner: Saving..." --expect-log "busyspinner off" --expect-log "datastore: add container 0x69D6EAA4 under root = id 1" --expect-log "datastore: id 2 = 42.5" --expect-log "datastore: removed id 1 (6 entries)" --expect-log "PASS ui_feedback")
  add_test(NAME luau_scenario_script_helpers
           COMMAND g6_luau_runner "${_g6_luau_lib}" "${CMAKE_CURRENT_SOURCE_DIR}/luau/tests/scenarios/script_helpers.luau"
                   1500 --expect-clean --expect-log "draw rect 0.500 0.080 0.320 0.050 heading 0.0 rgba 0 0 0 160 p0 -1" --expect-log "draw rect 0.250 0.750 0.100 0.200 heading 45.0 rgba 255 0 10 255 p0 -1" --expect-log "draw sprite 0x1 0x2 0.100 0.200 0.300 0.400 heading 0.0 rgba 255 255 255 128 uv 0.000 0.000 1.000 0.500" --expect-log "objective shown: Hold the line (200 ms)" --expect-log "objective cleared" --expect-log "objective shown: Forever (-1 ms)" --expect-log "blackboard hash on 0x100: 0x9f361a6c = 0x1081ee65 (remove timer -1)" --expect-log "decor string on 0x100: 0xbe70acad = 0x88f29488" --expect-log "task react 0x100: to 0x2001 at 1.0 2.0 3.0 reaction 0x88ff21d9 p6 0.50 p7 1.50 p8 2" --expect-log "relationship group added 0xd06c2511" --expect-log "relationship group removed 0xd06c2511" --expect-log "PASS script_helpers")
  add_test(NAME luau_scenario_hotkeys_hold
           COMMAND g6_luau_runner "${_g6_luau_lib}" "${CMAKE_CURRENT_SOURCE_DIR}/luau/tests/scenarios/hotkeys_hold.luau"
                   2000 --press INPUT_CONTEXT@96 --press INPUT_CONTEXT@400+800 --press INPUT_SPRINT@1504+300 --press INPUT_CONTEXT@1520+100 --press INPUT_JUMP@0+600 --expect-clean --expect-log "PASS hotkeys_hold")
  # the draw layer and the game-drawn menu (@gta6/draw, @gta6/menu): the example's draw log equals the C++ menu's
  # (menu_draw_log) and the Python twin's (test_menu.py)
  add_test(NAME luau_example_native_menu
           COMMAND g6_luau_runner "${_g6_luau_lib}" "${CMAKE_CURRENT_SOURCE_DIR}/luau/examples/native_menu/init.luau"
                   1700 --press KEY_F4@96 --press KEY_ENTER@160 --press KEY_DOWN@224 --press KEY_ENTER@256 --press KEY_DOWN@320 --press KEY_LEFT@352 --press KEY_LEFT@384 --press KEY_DOWN@448 --press KEY_RIGHT@480 --press KEY_DOWN@544 --press KEY_ENTER@576 --press KEY_DOWN@640 --press KEY_LEFT@672 --press KEY_UP@736 --press KEY_ENTER@768 --press KEY_BACKSPACE@832 --press KEY_DOWN@896+600 --press KEY_BACKSPACE@1600 --expect-clean --expect-log "god mode ON" --expect-log "healed" --expect-log "time scale 0.50" --expect-log "clock 22:00 (Night)" --expect-log "max wanted level 4" --expect-log "wanted level cleared"
                   --expect-draw-log "${CMAKE_CURRENT_SOURCE_DIR}/tests/draw/native_menu.draw.txt")
  add_test(NAME luau_scenario_draw_menu
           COMMAND g6_luau_runner "${_g6_luau_lib}" "${CMAKE_CURRENT_SOURCE_DIR}/luau/tests/scenarios/draw_menu.luau"
                   1900 --press KEY_F4@48 --press KEY_ENTER@96 --press KEY_DOWN@128 --press KEY_ENTER@160 --press KEY_DOWN@192 --press KEY_RIGHT@224 --press KEY_RIGHT@256 --press KEY_DOWN@288 --press KEY_RIGHT@320 --press KEY_RIGHT@352 --press KEY_RIGHT@384 --press KEY_UP@416 --press KEY_UP@448 --press KEY_UP@480 --press KEY_UP@512 --press KEY_ENTER@544 --press KEY_ENTER@576 --press KEY_DOWN@608 --press KEY_DOWN@640 --press KEY_DOWN@672 --press KEY_DOWN@704 --press KEY_DOWN@736 --press KEY_DOWN@768 --press KEY_DOWN@800 --press KEY_DOWN@832 --press KEY_DOWN@864 --press KEY_DOWN@896 --press KEY_DOWN@928 --press KEY_DOWN@960 --press KEY_DOWN@992 --press KEY_DOWN@1024 --press KEY_DOWN@1056 --press KEY_DOWN@1088+640 --press KEY_BACKSPACE@1760 --press KEY_BACKSPACE@1792 --press KEY_F4@1824
                   --expect-clean --expect-log "PASS draw_menu" --expect-draw "rect 80.0 80.0 480.0 84.0 #2F6FB0FF" --expect-draw "1 / 5" --expect-draw "rect 80.0 244.0 480.0 42.0 #F0F0F0EB" --expect-draw "< 1.50 >" --expect-draw "VEHICLES" --expect-draw "16 / 21" --expect-draw "20 / 21" --expect-draw "rect 80.0 622.0 480.0 26.0 #000000E1" --expect-draw "You take no damage" --expect-draw "uv 0.000 0.000 0.500 1.000 rot 45.0" --expect-draw "layer 3" --expect-draw "rect 100.0 100.0 50.0 2.0 #50C85AFF")
  # the host's stop event (G-086): toggles off, every script cancelled
  add_test(NAME luau_stop_event_god_mode
           COMMAND g6_luau_runner "${_g6_luau_lib}" "${CMAKE_CURRENT_SOURCE_DIR}/luau/examples/god_mode/init.luau"
                   3008 --press INPUT_DETONATE@496 --unload-at 1504 --damage 50@2000 --expect-clean --expect-log "god mode ON" --expect-log "god mode OFF" --expect-live 0)
  file(GLOB _g6_luau_tests CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/luau/tests/*.luau")
  foreach(_test ${_g6_luau_tests})
    get_filename_component(_name "${_test}" NAME_WE)
    add_test(NAME luau_${_name}
             COMMAND g6_luau_runner "${_g6_luau_lib}" "${_test}" 3000 --press 51@480 --expect-clean
                     --expect-log "PASS ${_name}")
  endforeach()
  # Tests that log an error on purpose: no --expect-clean.
  file(GLOB _g6_luau_err_tests CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/luau/tests/expect_errors/*.luau")
  foreach(_test ${_g6_luau_err_tests})
    get_filename_component(_name "${_test}" NAME_WE)
    add_test(NAME luau_${_name}
             COMMAND g6_luau_runner "${_g6_luau_lib}" "${_test}" 500 --expect-log "PASS ${_name}")
  endforeach()
  add_test(NAME luau_plugin_check
           COMMAND g6_luau_plugin_check $<TARGET_FILE:g6_luau_plugin> "${_g6_luau_lib}"
                   "${CMAKE_CURRENT_SOURCE_DIR}/luau/examples")

  # Type check of luau/lib, luau/examples and luau/tests against the host-module stubs in luau/types.
  if(G6_LUAU_ANALYZE)
    add_custom_target(g6_luau_analyze ALL)
    add_dependencies(g6_luau_analyze Luau.Analyze.CLI)
    add_test(NAME luau_analyze
             COMMAND ${CMAKE_COMMAND} -DLUAU_ANALYZE=$<TARGET_FILE:Luau.Analyze.CLI>
                     "-DSDK_DIR=${CMAKE_CURRENT_SOURCE_DIR}" "-DSTAGE_DIR=${CMAKE_CURRENT_BINARY_DIR}/luau_analyze"
                     -P "${CMAKE_CURRENT_SOURCE_DIR}/luau/analyze.cmake")
  endif()
endif()

# ---------------------------------------------------------------- in-game Python host (optional)
# sdk/python/host: g6_python.dll, a runtime plugin embedding CPython 3.12 (sdk/docs/python_host.md), and
# g6_python_test, which runs it against gta6mod_mock and the shared mock world. Mirrors sdk/python/host/build.cmd.
option(G6_WITH_PYTHON_HOST "Build g6_python.dll and g6_python_test (Windows x64, CPython 3.12 headers and libs)" OFF)
if(G6_WITH_PYTHON_HOST)
  if(NOT WIN32 OR NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
    message(FATAL_ERROR "G6_WITH_PYTHON_HOST needs a Windows x64 toolchain")
  endif()
  set(G6_PYTHON_HOME "" CACHE PATH "CPython 3.12 home (include/Python.h, libs/python312.lib, python312.dll); empty = %LOCALAPPDATA%/Programs/Python/Python312")
  set(_g6_py_home "${G6_PYTHON_HOME}")
  if(NOT _g6_py_home)
    file(TO_CMAKE_PATH "$ENV{LOCALAPPDATA}/Programs/Python/Python312" _g6_py_home)
  endif()
  foreach(_f include/Python.h libs/python312.lib python312.dll)
    if(NOT EXISTS "${_g6_py_home}/${_f}")
      message(FATAL_ERROR "G6_WITH_PYTHON_HOST: ${_g6_py_home}/${_f} not found; set G6_PYTHON_HOME to a CPython 3.12 install")
    endif()
  endforeach()
  message(STATUS "g6_python: CPython 3.12 from ${_g6_py_home}")

  add_library(g6_python SHARED python/host/g6_python.cpp)
  set_target_properties(g6_python PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON
                        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/python")
  target_include_directories(g6_python PRIVATE include)
  target_include_directories(g6_python SYSTEM PRIVATE "${_g6_py_home}/include")
  target_compile_definitions(g6_python PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX UNICODE _UNICODE NDEBUG)
  g6_strict(g6_python)
  if(MSVC)
    target_compile_options(g6_python PRIVATE /EHsc /GS)
  endif()
  # python312.dll is delay-loaded: the plugin loads without Python and LoadLibraryExW's [python] home first.
  target_link_directories(g6_python PRIVATE "${_g6_py_home}/libs")
  target_link_libraries(g6_python PRIVATE python312 delayimp kernel32)
  target_link_options(g6_python PRIVATE /DELAYLOAD:python312.dll)
  if(NOT EXISTS "${CMAKE_CURRENT_BINARY_DIR}/python/g6_python.ini")
    file(COPY "${CMAKE_CURRENT_SOURCE_DIR}/python/host/g6_python.ini" DESTINATION "${CMAKE_CURRENT_BINARY_DIR}/python")
  endif()

  set(_g6_py_test_dir "${CMAKE_CURRENT_BINARY_DIR}/python_test")
  add_executable(g6_python_test python/host/tests/g6_python_test.cpp runtime/src/mock_world.cpp runtime/src/ui_retained.cpp)
  set_target_properties(g6_python_test PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON
                        RUNTIME_OUTPUT_DIRECTORY "${_g6_py_test_dir}")
  target_include_directories(g6_python_test PRIVATE include runtime/src)
  target_compile_definitions(g6_python_test PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX UNICODE _UNICODE)
  target_link_libraries(g6_python_test PRIVATE gta6mod_mock)
  g6_strict(g6_python_test)
  if(MSVC)
    target_compile_options(g6_python_test PRIVATE /EHsc)
  endif()
  add_dependencies(g6_python_test g6_python)
  add_custom_command(TARGET g6_python_test POST_BUILD
                     COMMAND ${CMAKE_COMMAND} -E copy_if_different $<TARGET_FILE:gta6mod_mock> "${_g6_py_test_dir}")
  add_test(NAME g6_python_test
           COMMAND g6_python_test $<TARGET_FILE:g6_python> "${CMAKE_CURRENT_SOURCE_DIR}" "${_g6_py_home}"
                   "${_g6_py_test_dir}/work")
endif()

# ---------------------------------------------------------------- in-game runtime (optional)
# sdk/runtime/loader: gta6mod_runtime.dll for GTA VI 1.0.2.1 under a VIctory-style host.
# Mirrors sdk/runtime/loader/build.cmd (clang-cl, C++20, /W4 /WX, static CRT, PDB).
option(G6_WITH_RUNTIME_LOADER "Build sdk/runtime/loader (gta6mod_runtime.dll, Windows x64 only)" OFF)
if(G6_WITH_RUNTIME_LOADER)
  if(NOT WIN32 OR NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
    message(FATAL_ERROR "G6_WITH_RUNTIME_LOADER needs a Windows x64 toolchain")
  endif()
  set(G6_LOADER_SRC
    runtime/loader/src/runtime.cpp runtime/loader/src/hook.cpp runtime/loader/src/x64_decode.cpp
    runtime/loader/src/pattern_scan.cpp runtime/loader/src/identity.cpp runtime/loader/src/natives.cpp
    runtime/loader/src/script_objects.cpp
    runtime/loader/src/scheduler.cpp runtime/loader/src/log.cpp runtime/loader/src/game_clock.cpp
    runtime/loader/src/vfs.cpp runtime/loader/src/guard.cpp runtime/loader/src/binder.cpp runtime/loader/src/ui_content.cpp runtime/loader/src/assets.cpp
    runtime/loader/src/input.cpp
    runtime/loader/src/vehicle_state.cpp
    runtime/loader/src/inventory.cpp
    runtime/loader/src/ui_apps.cpp
    runtime/loader/src/drivetrain.cpp
    runtime/loader/src/draw.cpp
    runtime/src/ui_retained.cpp runtime/src/settings_core.cpp)
  add_library(gta6mod_runtime SHARED ${G6_LOADER_SRC})
  set_target_properties(gta6mod_runtime PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON)
  target_include_directories(gta6mod_runtime PRIVATE include runtime/loader/src runtime/loader/ui runtime/src)
  target_compile_definitions(gta6mod_runtime PRIVATE G6_BUILDING_RUNTIME=1 WIN32_LEAN_AND_MEAN NOMINMAX UNICODE _UNICODE)
  g6_strict(gta6mod_runtime)
  if(MSVC)
    target_compile_options(gta6mod_runtime PRIVATE /EHsc /GS /Zi)
    target_link_options(gta6mod_runtime PRIVATE /DEBUG /OPT:REF /OPT:ICF)
  endif()
  target_link_libraries(gta6mod_runtime PRIVATE bcrypt iphlpapi kernel32 user32 gdi32)
  # build.cmd copies the default ini next to the DLL once and never overwrites a user's copy.
  if(NOT EXISTS "${CMAKE_CURRENT_BINARY_DIR}/gta6mod_runtime.ini")
    file(COPY "${CMAKE_CURRENT_SOURCE_DIR}/runtime/loader/gta6mod_runtime.ini"
         DESTINATION "${CMAKE_CURRENT_BINARY_DIR}")
  endif()

  add_executable(g6_loader_selftest runtime/loader/tests/loader_selftest.cpp)
  set_target_properties(g6_loader_selftest PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON
                        OUTPUT_NAME loader_selftest)
  target_include_directories(g6_loader_selftest PRIVATE include runtime/loader/src runtime/src)
  target_compile_definitions(g6_loader_selftest PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
  g6_strict(g6_loader_selftest)
  if(MSVC)
    target_compile_options(g6_loader_selftest PRIVATE /EHsc $<$<CONFIG:Release>:/O1>)
  endif()
  add_dependencies(g6_loader_selftest gta6mod_runtime)
  # Set G6_DUMP (folder holding game_scarlett_master.exe) in the environment before ctest to
  # include the read-only dump checks; without it they print "dump: skipped".
  add_test(NAME loader_selftest COMMAND g6_loader_selftest $<TARGET_FILE:gta6mod_runtime>)

  add_executable(g6_vehicle_state_test runtime/loader/tests/vehicle_state_test.cpp runtime/loader/src/vehicle_state.cpp)
  set_target_properties(g6_vehicle_state_test PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON
                        OUTPUT_NAME vehicle_state_test)
  target_include_directories(g6_vehicle_state_test PRIVATE runtime/loader/src)
  target_compile_definitions(g6_vehicle_state_test PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
  g6_strict(g6_vehicle_state_test)
  if(MSVC)
    target_compile_options(g6_vehicle_state_test PRIVATE /EHsc)
  endif()
  add_test(NAME vehicle_state_test COMMAND g6_vehicle_state_test)

  # Read-only inventory / money / owned cars (API 0.9): pure parts, the self-check on a fake image, the table on fake
  # game functions; with G6_DUMP set, the pins against game_scarlett_master.exe.
  add_executable(g6_inventory_test runtime/loader/tests/inventory_test.cpp runtime/loader/src/inventory.cpp)
  set_target_properties(g6_inventory_test PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON OUTPUT_NAME inventory_test)
  target_include_directories(g6_inventory_test PRIVATE include runtime/loader/src)
  target_compile_definitions(g6_inventory_test PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
  g6_strict(g6_inventory_test)
  if(MSVC)
    target_compile_options(g6_inventory_test PRIVATE /EHsc)
  endif()
  add_test(NAME inventory_test COMMAND g6_inventory_test)
  # UI apps (ui_apps.cpp): a fake image holding the pinned code; the calls run it with execute rights.
  add_executable(g6_ui_apps_test runtime/loader/tests/ui_apps_test.cpp runtime/loader/src/ui_apps.cpp)
  set_target_properties(g6_ui_apps_test PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON OUTPUT_NAME ui_apps_test)
  target_include_directories(g6_ui_apps_test PRIVATE runtime/loader/src)
  target_compile_definitions(g6_ui_apps_test PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
  g6_strict(g6_ui_apps_test)
  if(MSVC)
    target_compile_options(g6_ui_apps_test PRIVATE /EHsc)
  endif()
  add_test(NAME ui_apps_test COMMAND g6_ui_apps_test)
  # Asset overlay (assets.cpp): fake resource maps and stores, a real hook on a fake TxdStore Load.
  add_executable(g6_assets_test runtime/loader/tests/assets_test.cpp runtime/loader/src/assets.cpp runtime/loader/src/hook.cpp
    runtime/loader/src/x64_decode.cpp runtime/loader/src/identity.cpp runtime/loader/src/log.cpp runtime/loader/src/vfs.cpp)
  set_target_properties(g6_assets_test PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON OUTPUT_NAME assets_test)
  target_include_directories(g6_assets_test PRIVATE runtime/loader/src include)
  target_compile_definitions(g6_assets_test PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
  target_link_libraries(g6_assets_test PRIVATE bcrypt)
  g6_strict(g6_assets_test)
  if(MSVC)
    target_compile_options(g6_assets_test PRIVATE /EHsc)
  endif()
  add_test(NAME assets_test COMMAND g6_assets_test)

  # Mod settings core (runtime/src/settings_core.cpp) on its own: JSON, settings.json checks, values, files, events.
  add_executable(g6_settings_test runtime/loader/tests/settings_test.cpp runtime/src/settings_core.cpp)
  set_target_properties(g6_settings_test PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON OUTPUT_NAME settings_test)
  target_include_directories(g6_settings_test PRIVATE include runtime/src)
  target_compile_definitions(g6_settings_test PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX UNICODE _UNICODE)
  g6_strict(g6_settings_test)
  if(MSVC)
    target_compile_options(g6_settings_test PRIVATE /EHsc)
  endif()
  add_test(NAME settings_test COMMAND g6_settings_test "${CMAKE_CURRENT_SOURCE_DIR}"
           "${CMAKE_CURRENT_BINARY_DIR}/settings_test_work")

  # Flags shared by build_inject.cmd and build_probe.cmd (C++20, /W4 /WX, /EHsc /GS, static CRT).
  function(g6_loader_tool target)
    set_target_properties(${target} PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON)
    target_compile_definitions(${target} PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX UNICODE _UNICODE)
    g6_strict(${target})
    if(MSVC)
      target_compile_options(${target} PRIVATE /EHsc /GS)
    endif()
  endfunction()

  # g6inject.exe (build_inject.cmd). Its test binaries go to inject_test/ beside it, where inject_test
  # also looks for ..\gta6mod_runtime.dll (late-load smoke test). The x86 binaries for the
  # architecture-mismatch cases are not built here (one toolchain, one architecture): those cases SKIP.
  add_executable(g6inject runtime/loader/tools/inject/g6inject.cpp)
  g6_loader_tool(g6inject)
  target_include_directories(g6inject PRIVATE runtime/loader/tools/inject)
  if(MSVC)
    target_compile_options(g6inject PRIVATE /Zi)
    target_link_options(g6inject PRIVATE /DEBUG)
  endif()
  target_link_libraries(g6inject PRIVATE kernel32)

  set(_g6_inject_dir "${CMAKE_CURRENT_BINARY_DIR}/inject_test")
  add_executable(g6inject_target runtime/loader/tests/inject/inject_target.cpp)
  add_library(g6inject_image SHARED runtime/loader/tests/inject/inject_image_dll.cpp)
  set_target_properties(g6inject_image PROPERTIES OUTPUT_NAME victory-image-0000000000000000)
  add_library(g6inject_marker SHARED runtime/loader/tests/inject/inject_marker_dll.cpp)
  add_executable(g6_inject_test runtime/loader/tests/inject/inject_test.cpp)
  set_target_properties(g6_inject_test PROPERTIES OUTPUT_NAME inject_test)
  target_include_directories(g6_inject_test PRIVATE runtime/loader/tools/inject)
  foreach(_t g6inject_target g6inject_image g6inject_marker g6_inject_test)
    g6_loader_tool(${_t})
    set_target_properties(${_t} PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${_g6_inject_dir}")
  endforeach()
  add_dependencies(g6_inject_test g6inject g6inject_target g6inject_image g6inject_marker gta6mod_runtime)
  add_test(NAME inject_test COMMAND g6_inject_test $<TARGET_FILE:g6inject>)

  # g6probe plugin (build_probe.cmd): probe/g6probe.dll plus a default g6probe.ini, copied once and
  # never over a user's copy; unit test and mock-world test in probe_test/.
  add_library(g6probe SHARED runtime/loader/plugins/g6probe/g6probe.cpp)
  g6_loader_tool(g6probe)
  set_target_properties(g6probe PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/probe")
  target_include_directories(g6probe PRIVATE include runtime/loader/plugins/g6probe)
  if(MSVC)
    target_compile_options(g6probe PRIVATE /Zi)
    target_link_options(g6probe PRIVATE /DEBUG /OPT:REF /OPT:ICF)
  endif()
  target_link_libraries(g6probe PRIVATE kernel32 user32)
  if(NOT EXISTS "${CMAKE_CURRENT_BINARY_DIR}/probe/g6probe.ini")
    file(COPY "${CMAKE_CURRENT_SOURCE_DIR}/runtime/loader/plugins/g6probe/g6probe.ini"
         DESTINATION "${CMAKE_CURRENT_BINARY_DIR}/probe")
  endif()

  set(_g6_probe_dir "${CMAKE_CURRENT_BINARY_DIR}/probe_test")
  add_executable(g6probe_test runtime/loader/tests/probe/g6probe_test.cpp)
  target_include_directories(g6probe_test PRIVATE include runtime/loader/plugins/g6probe runtime/loader/src)
  add_library(g6probe_fake_title SHARED runtime/loader/tests/probe/fake_title.cpp)
  set_target_properties(g6probe_fake_title PROPERTIES OUTPUT_NAME fake_title)
  add_executable(g6probe_mock_test runtime/loader/tests/probe/probe_mock_test.cpp)
  set_target_properties(g6probe_mock_test PROPERTIES OUTPUT_NAME probe_mock_test)
  target_include_directories(g6probe_mock_test PRIVATE include)
  foreach(_t g6probe_test g6probe_fake_title g6probe_mock_test)
    g6_loader_tool(${_t})
    set_target_properties(${_t} PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${_g6_probe_dir}")
  endforeach()
  add_dependencies(g6probe_mock_test g6probe g6probe_fake_title gta6mod_mock)
  add_test(NAME g6probe_test COMMAND g6probe_test)

  # UI overlay (build_ui.cmd): g6ui.dll beside the runtime (loaded with [ui] overlay=1), its D3D12 test, and the
  # C++ trainer example plugin with its mock-world test. Dear ImGui (third_party/imgui, v1.91.9b) is built with
  # the same /W4 /WX and gta6mod/imgui_config.h as its user config (the scripts force-include the same header).
  set(_g6_imgui "${CMAKE_CURRENT_SOURCE_DIR}/third_party/imgui")
  add_library(g6_imgui_core STATIC ${_g6_imgui}/imgui.cpp ${_g6_imgui}/imgui_draw.cpp ${_g6_imgui}/imgui_tables.cpp
              ${_g6_imgui}/imgui_widgets.cpp)
  target_include_directories(g6_imgui_core PUBLIC ${_g6_imgui} include)
  target_compile_definitions(g6_imgui_core PUBLIC "IMGUI_USER_CONFIG=\"gta6mod/imgui_config.h\"")
  add_library(g6_imgui_win_dx12 STATIC ${_g6_imgui}/backends/imgui_impl_dx12.cpp ${_g6_imgui}/backends/imgui_impl_win32.cpp)
  target_compile_definitions(g6_imgui_win_dx12 PRIVATE IMGUI_IMPL_WIN32_DISABLE_GAMEPAD)
  target_link_libraries(g6_imgui_win_dx12 PUBLIC g6_imgui_core)
  foreach(_t g6_imgui_core g6_imgui_win_dx12)
    g6_loader_tool(${_t})
    # As build_ui.cmd: clang 20+ flags the unmodified upstream imgui_widgets.cpp:5002 under /WX.
    if(CMAKE_CXX_COMPILER_ID STREQUAL "Clang")
      target_compile_options(${_t} PRIVATE -Wno-uninitialized-const-pointer)
    endif()
  endforeach()

  add_library(g6ui SHARED runtime/loader/ui/g6ui.cpp runtime/loader/src/hook.cpp runtime/loader/src/x64_decode.cpp)
  g6_loader_tool(g6ui)
  target_include_directories(g6ui PRIVATE include runtime/loader/src runtime/loader/ui)
  target_link_libraries(g6ui PRIVATE g6_imgui_win_dx12 d3d12 dxgi d3dcompiler user32 gdi32 dwmapi kernel32)

  set(_g6_ui_dir "${CMAKE_CURRENT_BINARY_DIR}/ui_test")
  add_executable(g6ui_test runtime/loader/tests/ui/ui_test.cpp)
  set_target_properties(g6ui_test PROPERTIES OUTPUT_NAME ui_test)
  target_include_directories(g6ui_test PRIVATE include runtime/loader/ui)
  target_link_libraries(g6ui_test PRIVATE d3d12 dxgi user32)
  add_library(g6ui_test_plugin SHARED runtime/loader/tests/ui/ui_test_plugin.cpp)
  set_target_properties(g6ui_test_plugin PROPERTIES OUTPUT_NAME ui_test_plugin)
  target_link_libraries(g6ui_test_plugin PRIVATE g6_imgui_core user32)
  add_library(g6trainer SHARED runtime/loader/plugins/g6trainer/g6trainer.cpp)
  set_target_properties(g6trainer PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/trainer")
  target_include_directories(g6trainer PRIVATE include)
  add_executable(g6trainer_mock_test runtime/loader/tests/ui/trainer_mock_test.cpp)
  set_target_properties(g6trainer_mock_test PROPERTIES OUTPUT_NAME trainer_mock_test)
  target_include_directories(g6trainer_mock_test PRIVATE include)
  foreach(_t g6ui_test g6ui_test_plugin g6trainer g6trainer_mock_test)
    g6_loader_tool(${_t})
  endforeach()
  foreach(_t g6ui_test g6ui_test_plugin g6trainer_mock_test)
    set_target_properties(${_t} PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${_g6_ui_dir}")
  endforeach()
  add_dependencies(g6ui_test g6ui g6ui_test_plugin)
  add_dependencies(g6trainer_mock_test g6trainer gta6mod_mock)
  add_test(NAME ui_test COMMAND g6ui_test $<TARGET_FILE:g6ui> $<TARGET_FILE:g6ui_test_plugin>)
  add_test(NAME ui_test_warp COMMAND g6ui_test $<TARGET_FILE:g6ui> $<TARGET_FILE:g6ui_test_plugin> --warp)
  add_test(NAME trainer_mock_test COMMAND g6trainer_mock_test $<TARGET_FILE:gta6mod_mock> $<TARGET_FILE:g6trainer>)
  add_test(NAME probe_mock_test
           COMMAND g6probe_mock_test $<TARGET_FILE:gta6mod_mock> $<TARGET_FILE:g6probe>
                   $<TARGET_FILE:g6probe_fake_title> "${_g6_probe_dir}/work")
endif()
