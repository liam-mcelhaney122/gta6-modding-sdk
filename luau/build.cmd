@echo off
rem Build the Luau host with clang-cl (x64, C++17): no cmake needed.
rem   sdk\build\luau\g6_luau.dll          plugin DLL loaded by the runtime (talks only through g6_host_api)
rem   sdk\build\luau\g6_luau_runner.exe   offline runner, linked against gta6mod_mock.dll/.lib
rem   sdk\build\luau\gta6mod_mock.dll     mock runtime, rebuilt here from runtime\src\mock_backend.c
rem Luau itself is fetched (git, shallow) into sdk\build\_deps\luau-<tag> at the tag pinned by
rem G6_LUAU_TAG in sdk\CMakeLists.txt, and compiled once into sdk\build\luau\luau-<tag>.lib.
rem Usage: build.cmd [rebuild] [test]
rem   rebuild  recompile the Luau library too
rem   test     run the example mod, every sdk\luau\tests\*.luau (each must log "PASS <name>"), plugin_check,
rem            the draw layer's C++ menu checks (menu_mock_test, menu_draw_log) and the @gta6/draw / @gta6/menu runs
rem The tag below must equal G6_LUAU_TAG in sdk\CMakeLists.txt.
setlocal enabledelayedexpansion
set "HERE=%~dp0"
set "SDK=%HERE%.."
set "TAG=0.650"
set "LUAU=%SDK%\build\_deps\luau-%TAG%"
set "OUT=%SDK%\build\luau"
set "OBJ=%OUT%\obj"
set "LLVM=C:\Program Files\LLVM\bin"
if exist "%LLVM%\clang-cl.exe" (
  set "CXX=%LLVM%\clang-cl.exe"
  set "LIB_EXE=%LLVM%\llvm-lib.exe"
) else (
  where clang-cl >nul 2>nul || (echo clang-cl not found & exit /b 1)
  set "CXX=clang-cl"
  set "LIB_EXE=llvm-lib"
)
findstr /c:"set(G6_LUAU_TAG \"%TAG%\"" "%SDK%\CMakeLists.txt" >nul || (echo Luau tag %TAG% differs from G6_LUAU_TAG in sdk\CMakeLists.txt & exit /b 1)
set REBUILD=0
set TEST=0
for %%A in (%*) do (
  if /i "%%~A"=="rebuild" set REBUILD=1
  if /i "%%~A"=="test" set TEST=1
)

if not exist "%LUAU%\VM\include\lua.h" (
  where git >nul 2>nul || (echo Luau %TAG% missing at %LUAU% and git not found & exit /b 1)
  echo fetching Luau %TAG% into %LUAU%
  git -c advice.detachedHead=false clone --quiet --depth 1 --branch %TAG% https://github.com/luau-lang/luau.git "%LUAU%"
  if errorlevel 1 (echo FETCH FAILED: luau %TAG% & exit /b 1)
)
if not exist "%OBJ%\luau" mkdir "%OBJ%\luau"
if not exist "%OBJ%\host" mkdir "%OBJ%\host"

rem Luau sources: upstream flags (C++17, /D_CRT_SECURE_NO_WARNINGS), warnings not escalated.
set "LUAULIB=%OUT%\luau-%TAG%.lib"
if "%REBUILD%"=="1" if exist "%LUAULIB%" del /q "%LUAULIB%"
if not exist "%LUAULIB%" (
  echo compiling Luau %TAG% ^(Ast, Compiler, VM^)
  set "LFLAGS=/nologo /std:c++17 /O2 /EHsc /MT /W3 /D_CRT_SECURE_NO_WARNINGS /I"%LUAU%\Common\include" /I"%LUAU%\Ast\include" /I"%LUAU%\Compiler\include" /I"%LUAU%\VM\include""
  del /q "%OBJ%\luau\*.obj" 2>nul
  for %%D in (Ast Compiler VM) do (
    for %%F in ("%LUAU%\%%D\src\*.cpp") do (
      "%CXX%" !LFLAGS! /c "%%~fF" /Fo"%OBJ%\luau\%%D_%%~nF.obj"
      if errorlevel 1 (echo BUILD FAILED: %%D\src\%%~nxF & exit /b 1)
    )
  )
  "%LIB_EXE%" /nologo /out:"%LUAULIB%" "%OBJ%\luau\*.obj"
  if errorlevel 1 (echo BUILD FAILED: luau-%TAG%.lib & exit /b 1)
)

rem Our files: /W4 /WX.
set FLAGS=/nologo /std:c++17 /O2 /W4 /WX /EHsc /MT /D_CRT_SECURE_NO_WARNINGS
set INCS=/I"%SDK%\include" /I"%HERE%host" /I"%SDK%\runtime\src" /I"%LUAU%\VM\include" /I"%LUAU%\Compiler\include"

rem The mock with mod settings: settings_core.cpp and mock_settings.cpp are C++, compiled apart and linked in.
if not exist "%OBJ%\mocksettings" mkdir "%OBJ%\mocksettings"
"%CXX%" /nologo /O2 /W4 /WX /std:c++20 /EHsc /MT /DWIN32_LEAN_AND_MEAN /DNOMINMAX /DUNICODE /D_UNICODE /I"%SDK%\include" /c "%SDK%\runtime\src\settings_core.cpp" "%SDK%\runtime\src\mock_settings.cpp" /Fo"%OBJ%\mocksettings\\"
if errorlevel 1 (echo BUILD FAILED: mock settings objects & exit /b 1)
"%CXX%" /nologo /O2 /W4 /WX /std:c11 /MT /DG6_MOCK_SETTINGS=1 /I"%SDK%\include" /LD "%SDK%\runtime\src\mock_backend.c" "%OBJ%\mocksettings\settings_core.obj" "%OBJ%\mocksettings\mock_settings.obj" /Fo"%OBJ%\host\\" /Fe"%OUT%\gta6mod_mock.dll" -fuse-ld=lld
if errorlevel 1 (echo BUILD FAILED: gta6mod_mock.dll & exit /b 1)

"%CXX%" %FLAGS% %INCS% /c "%HERE%host\g6_luau.cpp" "%HERE%host\g6_luau_plugin.cpp" "%HERE%host\g6_luau_runner.cpp" "%SDK%\runtime\src\mock_world.cpp" /Fo"%OBJ%\host\\"
if errorlevel 1 (echo BUILD FAILED: luau host & exit /b 1)

"%CXX%" /nologo /MT /LD "%OBJ%\host\g6_luau_plugin.obj" "%OBJ%\host\g6_luau.obj" "%LUAULIB%" /Fe"%OUT%\g6_luau.dll" -fuse-ld=lld
if errorlevel 1 (echo BUILD FAILED: g6_luau.dll & exit /b 1)

"%CXX%" /nologo /MT "%OBJ%\host\g6_luau_runner.obj" "%OBJ%\host\mock_world.obj" "%OBJ%\host\g6_luau.obj" "%LUAULIB%" "%OUT%\gta6mod_mock.lib" /Fe"%OUT%\g6_luau_runner.exe" -fuse-ld=lld
if errorlevel 1 (echo BUILD FAILED: g6_luau_runner.exe & exit /b 1)

"%CXX%" %FLAGS% /I"%SDK%\include" "%HERE%tests\plugin_check.cpp" "%OUT%\gta6mod_mock.lib" /Fo"%OBJ%\host\\" /Fe"%OUT%\plugin_check.exe" -fuse-ld=lld
if errorlevel 1 (echo BUILD FAILED: plugin_check.exe & exit /b 1)

"%CXX%" /nologo /O2 /W4 /WX /std:c11 /MT /I"%SDK%\include" "%SDK%\tests\c\input_check.c" "%OUT%\gta6mod_mock.lib" /Fo"%OBJ%\host\\" /Fe"%OUT%\input_check.exe" -fuse-ld=lld
if errorlevel 1 (echo BUILD FAILED: input_check.exe & exit /b 1)
"%CXX%" /nologo /O2 /W4 /WX /std:c11 /MT /I"%SDK%\include" "%SDK%\tests\c\vehicle_check.c" "%OUT%\gta6mod_mock.lib" /Fo"%OBJ%\host\\" /Fe"%OUT%\vehicle_check.exe" -fuse-ld=lld
if errorlevel 1 (echo BUILD FAILED: vehicle_check.exe & exit /b 1)
"%CXX%" /nologo /O2 /W4 /WX /std:c11 /MT /I"%SDK%\include" "%SDK%\tests\c\inventory_check.c" "%OUT%\gta6mod_mock.lib" /Fo"%OBJ%\host\\" /Fe"%OUT%\inventory_check.exe" -fuse-ld=lld
if errorlevel 1 (echo BUILD FAILED: inventory_check.exe & exit /b 1)
"%CXX%" /nologo /O2 /W4 /WX /std:c11 /MT /I"%SDK%\include" "%SDK%\tests\c\ui_apps_check.c" "%OUT%\gta6mod_mock.lib" /Fo"%OBJ%\host\\" /Fe"%OUT%\ui_apps_check.exe" -fuse-ld=lld
if errorlevel 1 (echo BUILD FAILED: ui_apps_check.exe & exit /b 1)

rem gta6mod/menu.hpp needs C++20: the C++ menu's checks and the native_menu example's C++ twin (sdk\tests\draw).
"%CXX%" /nologo /std:c++20 /O2 /W4 /WX /EHsc /MT /D_CRT_SECURE_NO_WARNINGS /I"%SDK%\include" "%SDK%\tests\c\menu_mock_test.cpp" "%OUT%\gta6mod_mock.lib" /Fo"%OBJ%\host\\" /Fe"%OUT%\menu_mock_test.exe" -fuse-ld=lld
if errorlevel 1 (echo BUILD FAILED: menu_mock_test.exe & exit /b 1)
"%CXX%" /nologo /std:c++20 /O2 /W4 /WX /EHsc /MT /D_CRT_SECURE_NO_WARNINGS /I"%SDK%\include" /I"%SDK%\runtime\src" "%SDK%\tests\c\menu_draw_log.cpp" "%OBJ%\host\mock_world.obj" "%OUT%\gta6mod_mock.lib" /Fo"%OBJ%\host\\" /Fe"%OUT%\menu_draw_log.exe" -fuse-ld=lld
if errorlevel 1 (echo BUILD FAILED: menu_draw_log.exe & exit /b 1)
rem gta6mod/datastore.h (G-121): its C half compiled as C11, the C++ half against the mock world.
"%CXX%" /nologo /O2 /W4 /WX /std:c11 /MT /I"%SDK%\include" /c "%SDK%\tests\c\datastore_check_c.c" /Fo"%OBJ%\host\\"
if errorlevel 1 (echo BUILD FAILED: datastore_check_c.obj & exit /b 1)
"%CXX%" /nologo /std:c++20 /O2 /W4 /WX /EHsc /MT /D_CRT_SECURE_NO_WARNINGS /I"%SDK%\include" /I"%SDK%\runtime\src" "%SDK%\tests\c\datastore_check.cpp" "%OBJ%\host\datastore_check_c.obj" "%OBJ%\host\mock_world.obj" "%OUT%\gta6mod_mock.lib" /Fo"%OBJ%\host\\" /Fe"%OUT%\datastore_check.exe" -fuse-ld=lld
if errorlevel 1 (echo BUILD FAILED: datastore_check.exe & exit /b 1)

echo built: %OUT%\g6_luau.dll %OUT%\g6_luau_runner.exe
if "%TEST%"=="0" exit /b 0

echo --- input layer of the C ABI against the mock (sdk\docs\input.md)
"%OUT%\input_check.exe"
if errorlevel 1 (echo FAILED: input_check & exit /b 1)
echo --- vehicle state and drivetrain of the C ABI against the mock (sdk\docs\vehicle.md)
"%OUT%\vehicle_check.exe"
if errorlevel 1 (echo FAILED: vehicle_check & exit /b 1)
echo --- read-only inventory, money and owned cars of the C ABI against the mock (sdk\docs\inventory.md)
"%OUT%\inventory_check.exe"
if errorlevel 1 (echo FAILED: inventory_check & exit /b 1)
echo --- the game's UI apps of the C ABI against the mock registry (sdk\docs\ui_apps.md)
"%OUT%\ui_apps_check.exe"
if errorlevel 1 (echo FAILED: ui_apps_check & exit /b 1)
echo --- ScriptDatastoreRoot values of gta6mod/datastore.h against the mock world (G-121)
"%OUT%\datastore_check.exe"
if errorlevel 1 (echo FAILED: datastore_check & exit /b 1)
echo --- example: phone_log (the mock phone app; sdk\docs\ui_apps.md)
"%OUT%\g6_luau_runner.exe" "%HERE%lib" "%HERE%examples\phone_log\init.luau" 2500 --phone open@496 --phone contacts_main@1008 --phone phone_app_camera@1504 --phone close@2000 --expect-clean --expect-log "ui apps: read yes, launch yes, close yes; phone registered (why ok)" --expect-log "phone opened on cellphone" --expect-log "phone screen cellphone -> contacts_main" --expect-log "phone screen contacts_main -> phone_app_camera" --expect-log "phone closed (last screen phone_app_camera)"
if errorlevel 1 (echo FAILED: phone_log example & exit /b 1)
"%OUT%\g6_luau_runner.exe" "%HERE%lib" "%HERE%tests\scenarios\phone.luau" 1200 --phone open@96 --phone contacts_main@208 --phone 0x4AA67983@304 --phone close@400 --expect-clean --expect-log "PASS phone"
if errorlevel 1 (echo FAILED: phone scenario & exit /b 1)
echo --- example: manual_shift_input (host pads and keys, sdk\docs\input.md)
"%OUT%\g6_luau_runner.exe" "%HERE%lib" "%HERE%examples\manual_shift_input\init.luau" 3500 --press PAD_RB@496 --press KEY_2@1008 --press PAD_LB@1504 --press KEY_1@2000 --press PAD_A@2496+300 --focus 0@3008 --press PAD_RB@3104 --focus 1@3200 --expect-clean --expect-log "input: claiming unavailable (no LarpCity input page)" --expect-log "gear up: N -> 1" --expect-log "gear up: 1 -> 2" --expect-log "gear down: 2 -> 1" --expect-log "gear down: 1 -> N" --expect-log "clutch in (1.00)" --expect-log "clutch out after 304 ms" --expect-log-count "gear up:" 2
if errorlevel 1 (echo FAILED: manual_shift_input example & exit /b 1)
"%OUT%\g6_luau_runner.exe" "%HERE%lib" "%HERE%tests\scenarios\input_page.luau" 2000 --larp-page 1@0 --press PAD_RB@496+200 --axis PAD_LT=0:1@1008+160 --press PAD_X@1504 --expect-clean --expect-log "PASS input_page"
if errorlevel 1 (echo FAILED: input_page scenario & exit /b 1)
"%OUT%\g6_luau_runner.exe" "%HERE%lib" "%HERE%tests\scenarios\input_modal.luau" 1400 --press PAD_RB@496+200 --press PAD_RB@1008+100 --expect-clean --expect-log "PASS input_modal"
if errorlevel 1 (echo FAILED: input_modal scenario & exit /b 1)
"%OUT%\g6_luau_runner.exe" "%HERE%lib" "%HERE%tests\scenarios\input_keymap.luau" 1000 --larp-page 2@0 --press KEY_G@496 --expect-clean --expect-log "PASS input_keymap"
if errorlevel 1 (echo FAILED: input_keymap scenario & exit /b 1)
echo --- example: balances (the mock inventory; sdk\docs\inventory.md); the lines of the Python twin's test
"%OUT%\g6_luau_runner.exe" "%HERE%lib" "%HERE%examples\balances\init.luau" 1000 --vehicle driver@0 --expect-clean --expect-log "inventory 0xC0000001: cash 1500, stash 250, 545AA73A 10000, 3CC9BCDC 0, 060676CB 0, total 11750" --expect-log "owned cars: 2" --expect-log "  vehicle id 101, item 0x4D4F434C, not in an estate" --expect-log "  vehicle id 102, item 0x4D4F434D, estate 0x1001, car slot 0x2001" --expect-log "this car: not an owned car; can store: yes"
if errorlevel 1 (echo FAILED: balances example & exit /b 1)
echo --- example: drivetrain_probe (the mock car; sdk\docs\vehicle.md)
"%OUT%\g6_luau_runner.exe" "%HERE%lib" "%HERE%examples\drivetrain_probe\init.luau" 7000 --vehicle passenger@496 --vehicle driver@1008 --pedal 0.5@1008 --vehicle exit@6496 --expect-clean --expect-log "waiting: on foot" --expect-log "waiting: passenger" --expect-log "driving: gear 1, 802 rpm (idle 802, limit 6494), 6 forward gears" --expect-log "control shake 0 120 ms frequency 128" --expect-log "holding gear 2 for 3000 ms" --expect-log "gear 2 released: in gear 2," --expect-log "clutch open" --expect-log "revved to " --expect-log "probe done" --expect-log-count "waiting: on foot" 2
if errorlevel 1 (echo FAILED: drivetrain_probe example & exit /b 1)
"%OUT%\g6_luau_runner.exe" "%HERE%lib" "%HERE%tests\scenarios\vehicle.luau" 4000 --vehicle driver@96 --pedal 1@96 --pause 1@2000 --pause 0@2496 --vehicle passenger@2800 --vehicle driver@3008 --vehicle exit@3504 --expect-clean --expect-log "PASS vehicle"
if errorlevel 1 (echo FAILED: vehicle scenario & exit /b 1)
echo --- example: spawn_car (5000 ms, INPUT_CONTEXT pressed at 1008 ms)
"%OUT%\g6_luau_runner.exe" "%HERE%lib" "%HERE%examples\spawn_car\init.luau" 5000 --press INPUT_CONTEXT@1008
if errorlevel 1 (echo FAILED: spawn_car example & exit /b 1)
echo --- script-layer examples (sdk\docs\script_layer.md)
"%OUT%\g6_luau_runner.exe" "%HERE%lib" "%HERE%examples\god_mode\init.luau" 4000 --damage 50@496 --press INPUT_DETONATE@1008 --damage 50@2000 --press INPUT_DETONATE@3008 --damage 30@3504 --expect-clean --expect-log "god mode ON" --expect-log "god mode OFF"
if errorlevel 1 (echo FAILED: god_mode example & exit /b 1)
"%OUT%\g6_luau_runner.exe" "%HERE%lib" "%HERE%examples\never_wanted\init.luau" 4000 --press INPUT_VEH_HEADLIGHT@496 --wanted 3@1504 --press INPUT_VEH_HEADLIGHT@3008 --expect-clean --expect-log "never wanted ON (max wanted level was 5)" --expect-log "cleared wanted level 3" --expect-log "never wanted OFF (max wanted level restored to 5)"
if errorlevel 1 (echo FAILED: never_wanted example & exit /b 1)
"%OUT%\g6_luau_runner.exe" "%HERE%lib" "%HERE%examples\waypoint_teleport\init.luau" 3000 --press INPUT_VEH_DUCK@496 --waypoint 250,-400,0@1008 --press INPUT_VEH_DUCK@1504 --expect-clean --expect-log "no waypoint set" --expect-log "teleported to 250.0 -400.0 13.0"
if errorlevel 1 (echo FAILED: waypoint_teleport example & exit /b 1)
"%OUT%\g6_luau_runner.exe" "%HERE%lib" "%HERE%examples\vehicle_spawner\init.luau" 3000 --press INPUT_CONTEXT_SECONDARY@496 --damage 150@2000 --expect-clean --expect-log "spawned enduro and seated the player" --expect-log "repaired vehicle (850 -> 1000)"
if errorlevel 1 (echo FAILED: vehicle_spawner example & exit /b 1)
"%OUT%\g6_luau_runner.exe" "%HERE%lib" "%HERE%examples\time_control\init.luau" 3000 --press INPUT_MULTIPLAYER_INFO@496 --press INPUT_MULTIPLAYER_INFO@1008 --press INPUT_SPECIAL_ABILITY@1504 --press INPUT_MULTIPLAYER_INFO@1600+1200 --expect-clean --expect-log "time scale 0.50" --expect-log "time scale 0.20" --expect-log "clock 13:00" --expect-log "time scale reset to 1.00"
if errorlevel 1 (echo FAILED: time_control example & exit /b 1)
"%OUT%\g6_luau_runner.exe" "%HERE%lib" "%HERE%examples\objective_overlay\init.luau" 2000 --press INPUT_CONTEXT@496 --expect-clean --expect-log "objective set" --expect-log "objective displayed" --expect-log "objective gone" --expect-log "objective shown: Reach the marker (1000 ms)" --expect-log "draw rect 0.500 0.080 0.320 0.050 heading 0.0 rgba 0 0 0 160 p0 -1" --expect-log "objective cleared"
if errorlevel 1 (echo FAILED: objective_overlay example & exit /b 1)
echo --- example: street_race (race building blocks, sdk\docs\race.md): mock, as in game (--strict-status), stop event
"%OUT%\g6_luau_runner.exe" "%HERE%lib" "%HERE%examples\street_race\init.luau" 40000 --press INPUT_CONTEXT@496 --expect-clean --expect-log "route 31 points, 300 m" --expect-log "ai3 lap 1 in 12960 ms" --expect-log "ai3 finished 1 at 24960 ms" --expect-log "ai1 finished 3 at 30416 ms" --expect-log "you did not finish" --expect-log "standings: ai3, ai2, ai1, you" --expect-log-count "checkpoint " 18 --expect-log "blip 1 removed"
if errorlevel 1 (echo FAILED: street_race example & exit /b 1)
"%OUT%\g6_luau_runner.exe" "%HERE%lib" "%HERE%examples\street_race\init.luau" 40000 --strict-status --press INPUT_CONTEXT@496 --expect-clean --expect-log "route 31 points, 300 m" --expect-log "ai3 lap 1 in 12960 ms" --expect-log "ai3 finished 1 at 24960 ms" --expect-log "ai1 finished 3 at 30416 ms" --expect-log "you did not finish" --expect-log "standings: ai3, ai2, ai1, you" --expect-log-count "checkpoint " 18 --expect-log "blip 1 removed"
if errorlevel 1 (echo FAILED: street_race example, strict status & exit /b 1)
"%OUT%\g6_luau_runner.exe" "%HERE%lib" "%HERE%examples\street_race\init.luau" 12000 --press INPUT_CONTEXT@496 --strict-status --unload-at 8000 --expect-clean --expect-live 0 --expect-log "drive tasks cleared 0x2113" --expect-log "blip 1 removed"
if errorlevel 1 (echo FAILED: street_race stop event & exit /b 1)
"%OUT%\g6_luau_runner.exe" "%HERE%lib" "%HERE%tests\scenarios\race_optin.luau" 500 --strict-status --expect-clean --expect-log "PASS race_optin"
if errorlevel 1 (echo FAILED: race_optin scenario & exit /b 1)
echo --- UI example: trainer_menu (mock UI: clicks drive the menu)
"%OUT%\g6_luau_runner.exe" "%HERE%lib" "%HERE%examples\trainer_menu\init.luau" 3000 --damage 30@240 --ui-click "God mode@496" --damage 50@1008 --ui-click "Never wanted@1504" --wanted 3@2000 --ui-click Heal@2496 --expect-clean --expect-log "god mode ON" --expect-log "never wanted ON (max wanted level was 5)" --expect-log "cleared wanted level 3" --expect-log "healed" --expect-ui "text Player: -1000.0 -2000.0 15.0" --expect-ui "checkbox God mode = 1" --expect-ui-log "%SDK%\tests\ui\trainer_menu.ui.txt"
if errorlevel 1 (echo FAILED: trainer_menu example & exit /b 1)
echo --- UI example: hud_gauge (ui.draw: a tachometer HUD, menu hidden; transcript shared with hud_gauge.py)
"%OUT%\g6_luau_runner.exe" "%HERE%lib" "%HERE%examples\hud_gauge\init.luau" 1000 --ui-menu 0@0 --expect-clean --expect-ui "draw text 1755.0,954.8 size=36.0 #ffffffff center middle 3" --expect-ui-log "%SDK%\tests\ui\hud_gauge.ui.txt"
if errorlevel 1 (echo FAILED: hud_gauge example & exit /b 1)
echo --- draw layer: the C++ menu (menu.hpp), its native_menu twin, the Luau example and @gta6/draw + @gta6/menu checks
"%OUT%\menu_mock_test.exe"
if errorlevel 1 (echo FAILED: menu_mock_test & exit /b 1)
"%OUT%\menu_draw_log.exe" "%SDK%\tests\draw\native_menu.draw.txt"
if errorlevel 1 (echo FAILED: menu_draw_log & exit /b 1)
"%OUT%\g6_luau_runner.exe" "%HERE%lib" "%HERE%examples\native_menu\init.luau" 1700 --press KEY_F4@96 --press KEY_ENTER@160 --press KEY_DOWN@224 --press KEY_ENTER@256 --press KEY_DOWN@320 --press KEY_LEFT@352 --press KEY_LEFT@384 --press KEY_DOWN@448 --press KEY_RIGHT@480 --press KEY_DOWN@544 --press KEY_ENTER@576 --press KEY_DOWN@640 --press KEY_LEFT@672 --press KEY_UP@736 --press KEY_ENTER@768 --press KEY_BACKSPACE@832 --press KEY_DOWN@896+600 --press KEY_BACKSPACE@1600 --expect-clean --expect-log "god mode ON" --expect-log "healed" --expect-log "time scale 0.50" --expect-log "clock 22:00 (Night)" --expect-log "max wanted level 4" --expect-log "wanted level cleared" --expect-draw-log "%SDK%\tests\draw\native_menu.draw.txt"
if errorlevel 1 (echo FAILED: native_menu example & exit /b 1)
"%OUT%\g6_luau_runner.exe" "%HERE%lib" "%HERE%tests\scenarios\draw_menu.luau" 1900 --press KEY_F4@48 --press KEY_ENTER@96 --press KEY_DOWN@128 --press KEY_ENTER@160 --press KEY_DOWN@192 --press KEY_RIGHT@224 --press KEY_RIGHT@256 --press KEY_DOWN@288 --press KEY_RIGHT@320 --press KEY_RIGHT@352 --press KEY_RIGHT@384 --press KEY_UP@416 --press KEY_UP@448 --press KEY_UP@480 --press KEY_UP@512 --press KEY_ENTER@544 --press KEY_ENTER@576 --press KEY_DOWN@608 --press KEY_DOWN@640 --press KEY_DOWN@672 --press KEY_DOWN@704 --press KEY_DOWN@736 --press KEY_DOWN@768 --press KEY_DOWN@800 --press KEY_DOWN@832 --press KEY_DOWN@864 --press KEY_DOWN@896 --press KEY_DOWN@928 --press KEY_DOWN@960 --press KEY_DOWN@992 --press KEY_DOWN@1024 --press KEY_DOWN@1056 --press KEY_DOWN@1088+640 --press KEY_BACKSPACE@1760 --press KEY_BACKSPACE@1792 --press KEY_F4@1824 --expect-clean --expect-log "PASS draw_menu" --expect-draw "rect 80.0 80.0 480.0 84.0 #2F6FB0FF" --expect-draw "1 / 5" --expect-draw "rect 80.0 244.0 480.0 42.0 #F0F0F0EB" --expect-draw "< 1.50 >" --expect-draw "VEHICLES" --expect-draw "16 / 21" --expect-draw "20 / 21" --expect-draw "rect 80.0 622.0 480.0 26.0 #000000E1" --expect-draw "You take no damage" --expect-draw "uv 0.000 0.000 0.500 1.000 rot 45.0" --expect-draw "layer 3" --expect-draw "rect 100.0 100.0 50.0 2.0 #50C85AFF"
if errorlevel 1 (echo FAILED: draw_menu scenario & exit /b 1)
echo --- stop event (g6_luau_stop at 1504 ms): god_mode switched off, every script cancelled
"%OUT%\g6_luau_runner.exe" "%HERE%lib" "%HERE%examples\god_mode\init.luau" 3008 --press INPUT_DETONATE@496 --unload-at 1504 --damage 50@2000 --expect-clean --expect-log "god mode ON" --expect-log "god mode OFF" --expect-live 0
if errorlevel 1 (echo FAILED: stop event & exit /b 1)
echo --- tests
echo --- scenario: hotkeys_hold (held presses)
"%OUT%\g6_luau_runner.exe" "%HERE%lib" "%HERE%tests\scenarios\hotkeys_hold.luau" 2000 --press INPUT_CONTEXT@96 --press INPUT_CONTEXT@400+800 --press INPUT_SPRINT@1504+300 --press INPUT_CONTEXT@1520+100 --press INPUT_JUMP@0+600 --expect-clean --expect-log "PASS hotkeys_hold"
if errorlevel 1 (echo FAILED: hotkeys_hold scenario & exit /b 1)
echo --- scenario: objective (script String / text arguments, ui.objective)
"%OUT%\g6_luau_runner.exe" "%HERE%lib" "%HERE%tests\scenarios\objective.luau" 1500 --expect-clean --expect-log "busyspinner: Saving..." --expect-log "objective shown: Lose the cops (500 ms)" --expect-log "objective shown: Second (-1 ms)" --expect-log "objective cleared" --expect-log "PASS objective"
if errorlevel 1 (echo FAILED: objective scenario & exit /b 1)
"%OUT%\g6_luau_runner.exe" "%HERE%lib" "%HERE%tests\scenarios\ui_feedback.luau" 800 --expect-clean --expect-log "busyspinner: Saving..." --expect-log "busyspinner off" --expect-log "datastore: add container 0x69D6EAA4 under root = id 1" --expect-log "datastore: id 2 = 42.5" --expect-log "datastore: removed id 1 (6 entries)" --expect-log "PASS ui_feedback"
if errorlevel 1 (echo FAILED: ui_feedback scenario & exit /b 1)
echo --- scenario: script_helpers (registry, draw, objectiveDisplayed, hashed-name natives)
"%OUT%\g6_luau_runner.exe" "%HERE%lib" "%HERE%tests\scenarios\script_helpers.luau" 1500 --expect-clean --expect-log "draw rect 0.500 0.080 0.320 0.050 heading 0.0 rgba 0 0 0 160 p0 -1" --expect-log "draw rect 0.250 0.750 0.100 0.200 heading 45.0 rgba 255 0 10 255 p0 -1" --expect-log "draw sprite 0x1 0x2 0.100 0.200 0.300 0.400 heading 0.0 rgba 255 255 255 128 uv 0.000 0.000 1.000 0.500" --expect-log "objective shown: Hold the line (200 ms)" --expect-log "objective cleared" --expect-log "objective shown: Forever (-1 ms)" --expect-log "blackboard hash on 0x100: 0x9f361a6c = 0x1081ee65 (remove timer -1)" --expect-log "decor string on 0x100: 0xbe70acad = 0x88f29488" --expect-log "task react 0x100: to 0x2001 at 1.0 2.0 3.0 reaction 0x88ff21d9 p6 0.50 p7 1.50 p8 2" --expect-log "relationship group added 0xd06c2511" --expect-log "relationship group removed 0xd06c2511" --expect-log "PASS script_helpers"
if errorlevel 1 (echo FAILED: script_helpers scenario & exit /b 1)
echo --- scenario: ui_widgets (every @gta6/ui widget through mock interactions)
"%OUT%\g6_luau_runner.exe" "%HERE%lib" "%HERE%tests\scenarios\ui_widgets.luau" 1500 --ui-click Heal@96 --ui-click "God mode@96" --ui-set Wanted=4@96 --ui-set Speed=2.5@96 --ui-set Name=Jason@96 --ui-set Weather=Fog@96 --ui-click Advanced@96 --ui-click Second@96 --ui-set Tint=0.1,0.2,0.3,0.4@96 --ui-menu 0@496 --ui-menu 1@800 --expect-clean --expect-ui "checkbox God mode = 1" --expect-ui "tab_item Second (selected)" --expect-log "PASS ui_widgets" --expect-ui-log "%SDK%\tests\ui\ui_widgets.ui.txt"
if errorlevel 1 (echo FAILED: ui_widgets scenario & exit /b 1)
for %%T in ("%HERE%tests\*.luau") do (
  "%OUT%\g6_luau_runner.exe" "%HERE%lib" "%%~fT" 3000 --press 51@480 --expect-clean --expect-log "PASS %%~nT"
  if errorlevel 1 (echo FAILED: %%~nxT & exit /b 1)
)
echo --- tests that log errors on purpose (no --expect-clean)
for %%T in ("%HERE%tests\expect_errors\*.luau") do (
  "%OUT%\g6_luau_runner.exe" "%HERE%lib" "%%~fT" 500 --expect-log "PASS %%~nT"
  if errorlevel 1 (echo FAILED: %%~nxT & exit /b 1)
)
echo --- plugin: g6_luau.dll through g6_plugin_query/load/unload
"%OUT%\plugin_check.exe" "%OUT%\g6_luau.dll" "%HERE%lib" "%HERE%examples"
if errorlevel 1 (echo FAILED: plugin_check & exit /b 1)
echo all Luau tests passed
exit /b 0
