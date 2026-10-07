@echo off
cd /d "d:\Documents\SSEMod\NewMod\CommunityShaders"
set LOG=%TEMP%\cs-configure.log

rem vcpkg uses libcurl which reads the lowercase variants first; git (used for
rem some ports) reads its own http.proxy config. Set all four so both paths use
rem the local proxy, otherwise direct GitHub access is blocked.
set HTTP_PROXY=http://127.0.0.1:7890
set HTTPS_PROXY=http://127.0.0.1:7890
set http_proxy=http://127.0.0.1:7890
set https_proxy=http://127.0.0.1:7890

if not defined VCPKG_ROOT set "VCPKG_ROOT=C:\Program Files\Microsoft Visual Studio\18\Community\VC\vcpkg"

call "C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvars64.bat" > nul 2>&1

echo === ENV === > "%LOG%"
echo VCPKG_ROOT=%VCPKG_ROOT% >> "%LOG%"
echo === SUBMODULE STATUS === >> "%LOG%"
git submodule status >> "%LOG%" 2>&1
echo === CMAKE CONFIGURE ALL === >> "%LOG%"
cmake -S . --preset=ALL >> "%LOG%" 2>&1
echo CONFIGURE_EXIT=%ERRORLEVEL% >> "%LOG%"
echo === DONE === >> "%LOG%"
