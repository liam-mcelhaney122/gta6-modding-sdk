@echo off
rem Build the drivetrain module's offline test (build\drivetrain_test\drivetrain_test.exe) with clang-cl (x64, C++20,
rem /W4 /WX). The module is compiled into it from src\ (and, separately, into gta6mod_runtime.dll by build.cmd: API 0.6,
rem g6_host_api.drivetrain, sdk\docs\vehicle.md).
rem Usage: build_drivetrain.cmd [test]    "test" also runs it (set G6_DUMP to the dump folder for the exe-file checks)
setlocal
set "HERE=%~dp0"
set "LLVM=C:\Program Files\LLVM\bin"
if not exist "%LLVM%\clang-cl.exe" (
  where clang-cl >nul 2>nul || (echo clang-cl not found & exit /b 1)
  set "CXX=clang-cl"
) else (
  set "CXX=%LLVM%\clang-cl.exe"
)
set "OUT=%HERE%build\drivetrain_test"
if not exist "%OUT%" mkdir "%OUT%"
if not exist "%OUT%\obj" mkdir "%OUT%\obj"

"%CXX%" /nologo /std:c++20 /O2 /W4 /WX /EHsc /MT /GS /Zi /DWIN32_LEAN_AND_MEAN /DNOMINMAX /I"%HERE%..\..\include" /I"%HERE%src" "%HERE%tests\drivetrain\drivetrain_test.cpp" "%HERE%src\drivetrain.cpp" "%HERE%src\hook.cpp" "%HERE%src\x64_decode.cpp" "%HERE%src\pattern_scan.cpp" "%HERE%src\log.cpp" /Fo"%OUT%\obj\\" /Fd"%OUT%\obj\\" /Fe"%OUT%\drivetrain_test.exe" -fuse-ld=lld /link /DEBUG kernel32.lib
if errorlevel 1 (echo BUILD FAILED: drivetrain_test.exe & exit /b 1)
echo built: %OUT%\drivetrain_test.exe
if /i not "%~1"=="test" exit /b 0
"%OUT%\drivetrain_test.exe"
if errorlevel 1 (echo TEST FAILED: drivetrain_test.exe & exit /b 1)
exit /b 0
