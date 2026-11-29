@echo off
setlocal
rem Builds the Community Shaders AIO (all-in-one) tree in the NewMod fork.
rem Requires cs-configure-all.bat to have been run first.
rem Output: build\ALL\aio\  -> copy that folder's contents into the game Data folder.
cd /d "d:\Documents\SSEMod\NewMod\CommunityShaders"
set "LOG=build\ALL\cs-build-aio.log"

set HTTP_PROXY=http://127.0.0.1:7890
set HTTPS_PROXY=http://127.0.0.1:7890
set http_proxy=http://127.0.0.1:7890
set https_proxy=http://127.0.0.1:7890

if not defined VCPKG_ROOT set "VCPKG_ROOT=C:\Program Files\Microsoft Visual Studio\18\Community\VC\vcpkg"

call "C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvars64.bat" > nul 2>&1

echo === BUILD AIO === > "%LOG%"
echo SRC=%CD% >> "%LOG%"
cmake --build --preset=Dev >> "%LOG%" 2>&1
set "RC=%ERRORLEVEL%"
echo AIO_BUILD_EXIT=%RC% >> "%LOG%"
echo === DONE === >> "%LOG%"
rem Mirror the log to the terminal. `type` is cmd's own output, so the code page
rem 936 text stays intact instead of being mangled the way a PowerShell pipe would.
type "%LOG%"
exit /b %RC%
