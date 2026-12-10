@echo off
rem Build the UI overlay g6ui.dll, its offline test and the C++ trainer example plugin with clang-cl
rem (x64, C++20, /W4 /WX, static CRT).
rem Usage: build_ui.cmd [test]      "test" also runs build\ui_test\ui_test.exe (default adapter, then WARP)
rem Outputs:
rem   build\g6ui.dll                         loaded by gta6mod_runtime.dll when [ui] overlay=1 (keep it next to it)
rem   build\trainer\g6trainer.dll            example plugin (copy into <runtime folder>\plugins\)
rem   build\ui_test\ui_test.exe, ui_test_plugin.dll
rem Dear ImGui (sdk\third_party\imgui, v1.91.9b) is compiled with the same /W4 /WX; the one exception is
rem -Wno-uninitialized-const-pointer for the vendored files (clang 20+ flags imgui_widgets.cpp:5002, a
rem zero-length stb_textedit_replace of an uninitialised char that is never read). Our files get no exception.
setlocal
set "HERE=%~dp0"
set "LLVM=C:\Program Files\LLVM\bin"
if not exist "%LLVM%\clang-cl.exe" (
  where clang-cl >nul 2>nul || (echo clang-cl not found & exit /b 1)
  set "CXX=clang-cl"
) else (
  set "CXX=%LLVM%\clang-cl.exe"
)
set "OUT=%HERE%build"
set "UOUT=%OUT%\ui_test"
set "TROUT=%OUT%\trainer"
set "IMGUI=%HERE%..\..\third_party\imgui"
for %%D in ("%OUT%" "%OUT%\obj" "%OUT%\obj\ui" "%OUT%\obj\imgui" "%UOUT%" "%TROUT%") do if not exist "%%~D" mkdir "%%~D"

set FLAGS=/nologo /std:c++20 /O2 /W4 /WX /EHsc /MT /GS /Zi /DWIN32_LEAN_AND_MEAN /DNOMINMAX /DUNICODE /D_UNICODE /DIMGUI_IMPL_WIN32_DISABLE_GAMEPAD /FI"gta6mod/imgui_config.h"
set INCS=/I"%HERE%..\..\include" /I"%IMGUI%" /I"%HERE%src" /I"%HERE%ui"

"%CXX%" %FLAGS% -Wno-uninitialized-const-pointer %INCS% /c "%IMGUI%\imgui.cpp" "%IMGUI%\imgui_draw.cpp" "%IMGUI%\imgui_tables.cpp" "%IMGUI%\imgui_widgets.cpp" "%IMGUI%\backends\imgui_impl_dx12.cpp" "%IMGUI%\backends\imgui_impl_win32.cpp" /Fo"%OUT%\obj\imgui\\" /Fd"%OUT%\obj\imgui\\"
if errorlevel 1 (echo BUILD FAILED: Dear ImGui & exit /b 1)
set "IMCORE="%OUT%\obj\imgui\imgui.obj" "%OUT%\obj\imgui\imgui_draw.obj" "%OUT%\obj\imgui\imgui_tables.obj" "%OUT%\obj\imgui\imgui_widgets.obj""

"%CXX%" %FLAGS% %INCS% /LD "%HERE%ui\g6ui.cpp" "%HERE%src\hook.cpp" "%HERE%src\x64_decode.cpp" %IMCORE% "%OUT%\obj\imgui\imgui_impl_dx12.obj" "%OUT%\obj\imgui\imgui_impl_win32.obj" /Fo"%OUT%\obj\ui\\" /Fd"%OUT%\obj\ui\\" /Fe"%OUT%\g6ui.dll" -fuse-ld=lld /link /DEBUG /OPT:REF /OPT:ICF d3d12.lib dxgi.lib d3dcompiler.lib user32.lib gdi32.lib dwmapi.lib kernel32.lib
if errorlevel 1 (echo BUILD FAILED: g6ui.dll & exit /b 1)

"%CXX%" %FLAGS% %INCS% "%HERE%tests\ui\ui_test.cpp" /Fo"%OUT%\obj\ui\\" /Fd"%OUT%\obj\ui\\" /Fe"%UOUT%\ui_test.exe" -fuse-ld=lld /link d3d12.lib dxgi.lib user32.lib
if errorlevel 1 (echo BUILD FAILED: ui_test.exe & exit /b 1)
"%CXX%" %FLAGS% %INCS% /LD "%HERE%tests\ui\ui_test_plugin.cpp" %IMCORE% /Fo"%OUT%\obj\ui\\" /Fd"%OUT%\obj\ui\\" /Fe"%UOUT%\ui_test_plugin.dll" -fuse-ld=lld /link user32.lib
if errorlevel 1 (echo BUILD FAILED: ui_test_plugin.dll & exit /b 1)

"%CXX%" %FLAGS% %INCS% /LD "%HERE%plugins\g6trainer\g6trainer.cpp" /Fo"%OUT%\obj\ui\\" /Fd"%OUT%\obj\ui\\" /Fe"%TROUT%\g6trainer.dll" -fuse-ld=lld /link /DEBUG kernel32.lib
if errorlevel 1 (echo BUILD FAILED: g6trainer.dll & exit /b 1)
if not exist "%OUT%\drawprobe" mkdir "%OUT%\drawprobe"
"%CXX%" %FLAGS% %INCS% /LD "%HERE%plugins\g6drawprobe\g6drawprobe.cpp" /Fo"%OUT%\obj\ui\\" /Fd"%OUT%\obj\ui\\" /Fe"%OUT%\drawprobe\g6drawprobe.dll" -fuse-ld=lld /link /DEBUG kernel32.lib
if errorlevel 1 (echo BUILD FAILED: g6drawprobe.dll & exit /b 1)
if not exist "%OUT%\livecheck" mkdir "%OUT%\livecheck"
"%CXX%" %FLAGS% %INCS% /LD "%HERE%plugins\g6livecheck\g6livecheck.cpp" /Fo"%OUT%\obj\ui\\" /Fd"%OUT%\obj\ui\\" /Fe"%OUT%\livecheck\g6livecheck.dll" -fuse-ld=lld /link /DEBUG kernel32.lib
if errorlevel 1 (echo BUILD FAILED: g6livecheck.dll & exit /b 1)
if not exist "%OUT%\nativemenu" mkdir "%OUT%\nativemenu"
"%CXX%" %FLAGS% %INCS% /LD "%HERE%plugins\g6nativemenu\g6nativemenu.cpp" /Fo"%OUT%\obj\ui\\" /Fd"%OUT%\obj\ui\\" /Fe"%OUT%\nativemenu\g6nativemenu.dll" -fuse-ld=lld /link /DEBUG kernel32.lib
if errorlevel 1 (echo BUILD FAILED: g6nativemenu.dll & exit /b 1)
"%CXX%" %FLAGS% %INCS% "%HERE%tests\ui\trainer_mock_test.cpp" /Fo"%OUT%\obj\ui\\" /Fd"%OUT%\obj\ui\\" /Fe"%UOUT%\trainer_mock_test.exe" -fuse-ld=lld
if errorlevel 1 (echo BUILD FAILED: trainer_mock_test.exe & exit /b 1)
rem The mock with mod settings: settings_core.cpp and mock_settings.cpp are C++, compiled apart and linked in.
if not exist "%OUT%\obj\ui\mocksettings" mkdir "%OUT%\obj\ui\mocksettings"
"%CXX%" /nologo /O2 /W4 /WX /std:c++20 /EHsc /MT /DWIN32_LEAN_AND_MEAN /DNOMINMAX /DUNICODE /D_UNICODE /I"%HERE%..\..\include" /c "%HERE%..\src\settings_core.cpp" "%HERE%..\src\mock_settings.cpp" /Fo"%OUT%\obj\ui\mocksettings\\"
if errorlevel 1 (echo BUILD FAILED: mock settings objects & exit /b 1)
"%CXX%" /nologo /O2 /W4 /WX /std:c11 /MT /DG6_MOCK_SETTINGS=1 /I"%HERE%..\..\include" /LD "%HERE%..\src\mock_backend.c" "%OUT%\obj\ui\mocksettings\settings_core.obj" "%OUT%\obj\ui\mocksettings\mock_settings.obj" /Fo"%OUT%\obj\ui\\" /Fe"%UOUT%\gta6mod_mock.dll" -fuse-ld=lld
if errorlevel 1 (echo BUILD FAILED: ui_test\gta6mod_mock.dll & exit /b 1)
rem The Mods menu, the settings demo mod, and their end-to-end test on the mock (linked against its import lib)
if not exist "%OUT%\g6modmenu" mkdir "%OUT%\g6modmenu"
if not exist "%OUT%\g6settingsdemo" mkdir "%OUT%\g6settingsdemo"
"%CXX%" %FLAGS% %INCS% /LD "%HERE%plugins\g6modmenu\g6modmenu.cpp" /Fo"%OUT%\obj\ui\\" /Fd"%OUT%\obj\ui\\" /Fe"%OUT%\g6modmenu\g6modmenu.dll" -fuse-ld=lld /link /DEBUG kernel32.lib user32.lib
if errorlevel 1 (echo BUILD FAILED: g6modmenu.dll & exit /b 1)
"%CXX%" %FLAGS% %INCS% /LD "%HERE%plugins\g6settingsdemo\g6settingsdemo.cpp" /Fo"%OUT%\obj\ui\\" /Fd"%OUT%\obj\ui\\" /Fe"%OUT%\g6settingsdemo\g6settingsdemo.dll" -fuse-ld=lld /link /DEBUG kernel32.lib user32.lib
if errorlevel 1 (echo BUILD FAILED: g6settingsdemo.dll & exit /b 1)
rem the Mods menu's button glyphs (CC0, sdk\third_party\kenney_input_prompts) go next to it: deploy as plugins\g6modmenu\glyphs
if not exist "%OUT%\g6modmenu\glyphs" mkdir "%OUT%\g6modmenu\glyphs"
copy /y "%HERE%..\..\third_party\kenney_input_prompts\xbox\*.png" "%OUT%\g6modmenu\glyphs\" >nul
copy /y "%HERE%..\..\third_party\kenney_input_prompts\keyboard\*.png" "%OUT%\g6modmenu\glyphs\" >nul
rem preferred controller glyphs, when made locally (sdk\third_party\xbox_controller_icons\README.md): copied last, so they win
if exist "%HERE%..\..\third_party\xbox_controller_icons\glyphs\*.png" copy /y "%HERE%..\..\third_party\xbox_controller_icons\glyphs\*.png" "%OUT%\g6modmenu\glyphs\" >nul
"%CXX%" %FLAGS% %INCS% "%HERE%tests\ui\modmenu_mock_test.cpp" /Fo"%OUT%\obj\ui\\" /Fd"%OUT%\obj\ui\\" /Fe"%UOUT%\modmenu_mock_test.exe" -fuse-ld=lld /link "%UOUT%\gta6mod_mock.lib"
if errorlevel 1 (echo BUILD FAILED: modmenu_mock_test.exe & exit /b 1)

echo built: %OUT%\g6ui.dll %TROUT%\g6trainer.dll %OUT%\g6modmenu\g6modmenu.dll %OUT%\g6settingsdemo\g6settingsdemo.dll
rem Top-level test steps: an "exit /b 1" from a ( ) block with more commands after it exits 0 under cmd /c.
if /i not "%~1"=="test" exit /b 0
"%UOUT%\ui_test.exe" "%OUT%\g6ui.dll" "%UOUT%\ui_test_plugin.dll"
if errorlevel 1 (echo TEST FAILED: ui_test.exe & exit /b 1)
"%UOUT%\ui_test.exe" "%OUT%\g6ui.dll" "%UOUT%\ui_test_plugin.dll" --warp
if errorlevel 1 (echo TEST FAILED: ui_test.exe --warp & exit /b 1)
"%UOUT%\trainer_mock_test.exe" "%UOUT%\gta6mod_mock.dll" "%TROUT%\g6trainer.dll"
if errorlevel 1 (echo TEST FAILED: trainer_mock_test.exe & exit /b 1)
rem gta6mod_mock.dll is found next to the test exe
"%UOUT%\modmenu_mock_test.exe" "%OUT%\g6modmenu\g6modmenu.dll" "%OUT%\g6settingsdemo\g6settingsdemo.dll" "%HERE%..\.."
if errorlevel 1 (echo TEST FAILED: modmenu_mock_test.exe & exit /b 1)
exit /b 0
