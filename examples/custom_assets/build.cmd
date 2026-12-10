@echo off
rem Builds the example's texture dictionaries from assets\assets.json (sdk\docs\assets.md):
rem   assets\replace\txd\loading_screen_spinner.#td   needs the game dump (G6_DUMP or --dump) for the descriptor
rem   assets\add\txd\g6_example_icons.#td
rem then checks the package with the Python SDK. Needs Go (tools\phase3\rsc8go) and Python 3.
setlocal
set "HERE=%~dp0"
set "RSC8=%HERE%..\..\..\tools\phase3\rsc8go"
set "OUT=%HERE%build"
if not exist "%OUT%" mkdir "%OUT%"
pushd "%RSC8%" || exit /b 1
go build -o "%OUT%\rsc8go.exe" ./cmd/rsc8go
if errorlevel 1 (popd & echo BUILD FAILED: rsc8go & exit /b 1)
popd
python "%HERE%assets\src\make_images.py"
if errorlevel 1 exit /b 1
"%OUT%\rsc8go.exe" txdbuild --manifest "%HERE%assets\assets.json" %*
if errorlevel 1 (echo BUILD FAILED: txdbuild & exit /b 1)
pushd "%HERE%..\..\python" || exit /b 1
python -m gta6mod assets check "%HERE%."
set RC=%ERRORLEVEL%
popd
exit /b %RC%
