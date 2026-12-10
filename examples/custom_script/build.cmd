@echo off
rem Builds the example's script programs from assets\assets.json (sdk\docs\assets.md, "Script programs"):
rem   assets\add\script\g6_example_hello.#script   assembled from assets\scripts\g6_example_hello.g6s (g6script new)
rem   assets\replace\script\gym.#script            the dump's own 'gym' program, unchanged (g6script fit --hash)
rem then checks the package with the Python SDK. Needs the game dump (G6_DUMP or --dump: the codec keys and the
rem template header come from the player's own executable and archives), Rust (cargo) and Python 3.
setlocal
set "HERE=%~dp0"
set "G6S=%HERE%..\..\..\tools\decomp-rs"
set "DUMP=%G6_DUMP%"
if not "%~1"=="" set "DUMP=%~1"
if "%DUMP%"=="" (echo set G6_DUMP or pass the dump folder & exit /b 1)
tasklist /FI "IMAGENAME eq victory.exe" | find /I "victory.exe" >nul && (echo victory.exe is running: build later & exit /b 1)
tasklist /FI "IMAGENAME eq larp.exe" | find /I "larp.exe" >nul && (echo larp.exe is running: build later & exit /b 1)
pushd "%G6S%" || exit /b 1
cargo build --release --bin g6script
if errorlevel 1 (popd & echo BUILD FAILED: g6script & exit /b 1)
popd
pushd "%HERE%..\..\python" || exit /b 1
python -m gta6mod assets scripts "%HERE%." --dump "%DUMP%" --g6script "%G6S%\target\release\g6script.exe"
if errorlevel 1 (popd & echo BUILD FAILED: scripts & exit /b 1)
python -m gta6mod assets check "%HERE%."
set RC=%ERRORLEVEL%
popd
exit /b %RC%
