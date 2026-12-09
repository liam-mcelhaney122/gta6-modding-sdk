@echo off
rem Build the manual transmission mod with clang-cl (x64, C++20, /W4 /WX, static CRT) and lay out its package.
rem Usage: build.cmd [test]      "test" also runs the tests below
rem Outputs:
rem   sdk\runtime\loader\build\packages\manual_transmission\   the package to deploy: copy this folder to
rem       mod.json, settings.json, bin\manual_transmission.dll   <runtime folder>\packages\manual_transmission\
rem   build\mt_unit_test.exe       the pure parts: state machine, tuning, gauge geometry (no SDK runtime)
rem   build\mt_mock_test.exe       the plugin in the mock world: the mock car, mock settings, pad presses, the HUD
rem   build\gta6mod_mock.dll       the C mock runtime with settings (G6_MOCK_SETTINGS), built here
rem   build\test_package\manual_transmission\   the package copy the mock test loads (its settings change in memory)
rem The HUD transcript the mock test compares with is sdk\tests\ui\manual_transmission_hud.ui.txt
rem (rewrite it: build\mt_mock_test.exe build\gta6mod_mock.dll build\test_package\manual_transmission\bin\manual_transmission.dll --write-ui-log <file>).
setlocal
set "HERE=%~dp0"
set "SDK=%HERE%..\.."
set "LLVM=C:\Program Files\LLVM\bin"
if not exist "%LLVM%\clang-cl.exe" (
  where clang-cl >nul 2>nul || (echo clang-cl not found & exit /b 1)
  set "CXX=clang-cl"
) else (
  set "CXX=%LLVM%\clang-cl.exe"
)
set "OUT=%HERE%build"
set "PKG=%SDK%\runtime\loader\build\packages\manual_transmission"
set "TPKG=%OUT%\test_package\manual_transmission"
for %%D in ("%OUT%" "%OUT%\obj" "%OUT%\obj\unit" "%OUT%\obj\plugin" "%OUT%\obj\mock" "%OUT%\obj\mocksettings" "%OUT%\obj\mocktest" "%PKG%\bin" "%TPKG%\bin") do if not exist "%%~D" mkdir "%%~D"

set FLAGS=/nologo /std:c++20 /O2 /W4 /WX /EHsc /MT /GS /Zi /DWIN32_LEAN_AND_MEAN /DNOMINMAX
set INCS=/I"%SDK%\include" /I"%HERE%src"
set PURE="%HERE%src\mt_gearbox.cpp" "%HERE%src\mt_gauges.cpp"

"%CXX%" %FLAGS% %INCS% /I"%HERE%tests" "%HERE%tests\mt_unit_test.cpp" "%HERE%tests\gearbox_test.cpp" "%HERE%tests\tuning_test.cpp" "%HERE%tests\gauges_test.cpp" %PURE% /Fo"%OUT%\obj\unit\\" /Fd"%OUT%\obj\unit\\" /Fe"%OUT%\mt_unit_test.exe" -fuse-ld=lld
if errorlevel 1 (echo BUILD FAILED: mt_unit_test.exe & exit /b 1)

"%CXX%" %FLAGS% %INCS% /LD "%HERE%src\manual_transmission.cpp" %PURE% /Fo"%OUT%\obj\plugin\\" /Fd"%OUT%\obj\plugin\\" /Fe"%OUT%\manual_transmission.dll" -fuse-ld=lld /link /DEBUG kernel32.lib
if errorlevel 1 (echo BUILD FAILED: manual_transmission.dll & exit /b 1)

rem the package (deploy) and its test copy
copy /y "%HERE%package\mod.json" "%PKG%\mod.json" >nul && copy /y "%HERE%package\settings.json" "%PKG%\settings.json" >nul && copy /y "%OUT%\manual_transmission.dll" "%PKG%\bin\manual_transmission.dll" >nul
if errorlevel 1 (echo BUILD FAILED: package & exit /b 1)
copy /y "%HERE%package\mod.json" "%TPKG%\mod.json" >nul && copy /y "%HERE%package\settings.json" "%TPKG%\settings.json" >nul && copy /y "%OUT%\manual_transmission.dll" "%TPKG%\bin\manual_transmission.dll" >nul
if errorlevel 1 (echo BUILD FAILED: test package & exit /b 1)
if exist "%TPKG%\settings.user.json" del /q "%TPKG%\settings.user.json"

rem the mock with mod settings: settings_core.cpp and mock_settings.cpp are C++, compiled apart and linked in
"%CXX%" /nologo /O2 /W4 /WX /std:c++20 /EHsc /MT /DWIN32_LEAN_AND_MEAN /DNOMINMAX /DUNICODE /D_UNICODE /I"%SDK%\include" /c "%SDK%\runtime\src\settings_core.cpp" "%SDK%\runtime\src\mock_settings.cpp" /Fo"%OUT%\obj\mocksettings\\"
if errorlevel 1 (echo BUILD FAILED: mock settings & exit /b 1)
"%CXX%" /nologo /O2 /W4 /WX /std:c11 /MT /DG6_MOCK_SETTINGS=1 /I"%SDK%\include" /LD "%SDK%\runtime\src\mock_backend.c" "%OUT%\obj\mocksettings\settings_core.obj" "%OUT%\obj\mocksettings\mock_settings.obj" /Fo"%OUT%\obj\mock\\" /Fe"%OUT%\gta6mod_mock.dll" -fuse-ld=lld
if errorlevel 1 (echo BUILD FAILED: gta6mod_mock.dll & exit /b 1)
"%CXX%" %FLAGS% %INCS% /I"%HERE%tests" "%HERE%tests\mt_mock_test.cpp" /Fo"%OUT%\obj\mocktest\\" /Fd"%OUT%\obj\mocktest\\" /Fe"%OUT%\mt_mock_test.exe" -fuse-ld=lld
if errorlevel 1 (echo BUILD FAILED: mt_mock_test.exe & exit /b 1)

echo built: %OUT%
echo package: %PKG%
rem Top-level test steps: an "exit /b 1" from a ( ) block with more commands after it exits 0 under cmd /c.
if /i not "%~1"=="test" exit /b 0
"%OUT%\mt_unit_test.exe"
if errorlevel 1 (echo TEST FAILED: mt_unit_test.exe & exit /b 1)
"%OUT%\mt_mock_test.exe" "%OUT%\gta6mod_mock.dll" "%TPKG%\bin\manual_transmission.dll" --expect-ui-log "%SDK%\tests\ui\manual_transmission_hud.ui.txt"
if errorlevel 1 (echo TEST FAILED: mt_mock_test.exe & exit /b 1)
if not errorlevel 0 (echo TEST FAILED: mt_mock_test.exe crashed & exit /b 1)
exit /b 0
