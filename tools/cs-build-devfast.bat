@echo off
cd /d "d:\Documents\SSEMod\NewMod\CommunityShaders"
set LOG=%TEMP%\cs-devfast.log

set HTTP_PROXY=http://127.0.0.1:7890
set HTTPS_PROXY=http://127.0.0.1:7890
set http_proxy=http://127.0.0.1:7890
set https_proxy=http://127.0.0.1:7890

if not defined VCPKG_ROOT set "VCPKG_ROOT=C:\Program Files\Microsoft Visual Studio\18\Community\VC\vcpkg"

call "C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvars64.bat" > nul 2>&1

echo === DEVFAST BUILD retry === > "%LOG%"
cmake --build --preset=Dev-Fast >> "%LOG%" 2>&1
echo DEVFAST2_BUILD_EXIT=%ERRORLEVEL% >> "%LOG%"
echo === DONE === >> "%LOG%"
