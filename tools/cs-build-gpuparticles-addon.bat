@echo off
rem ============================================================
rem  Build the GPUParticles-only "addon" package (direction A).
rem  Pulls ONLY the GPUParticles feature + the CS DLL out of the
rem  full AIO tree. Core CS shaders, other features, settings and
rem  themes come from a base Community Shaders install, so this
rem  addon stays a true increment.
rem
rem  Prerequisite: tools\cs-build-aio.bat must have produced the
rem  full AIO tree first (build\ALL\aio).
rem ============================================================
setlocal

set "SRC=D:\Documents\SSEMod\NewMod\CommunityShaders\build\ALL\aio"
set "DST=D:\Documents\SSEMod\NewMod\CommunityShaders\build\ALL\gpuparticles-addon"
set "LOG=%TEMP%\cs-build-gpuparticles-addon.log"

> "%LOG%" echo ===GPUPARTICLES_ADDON_BUILD===

if not exist "%SRC%\SKSE\Plugins\CommunityShaders.dll" (
	>> "%LOG%" echo MISSING_SRC_DLL
	>> "%LOG%" echo Run tools\cs-build-aio.bat first to produce the AIO tree.
	type "%LOG%"
	exit /b 1
)

if exist "%DST%" rmdir /s /q "%DST%"

robocopy "%SRC%\SKSE\Plugins" "%DST%\SKSE\Plugins" CommunityShaders.dll /R:1 /W:1 /NFL /NDL /NP /NJH /NJS >> "%LOG%" 2>&1
robocopy "%SRC%\Shaders\Features" "%DST%\Shaders\Features" GPUParticles.ini /R:1 /W:1 /NFL /NDL /NP /NJH /NJS >> "%LOG%" 2>&1
robocopy "%SRC%\Shaders\GPUParticles" "%DST%\Shaders\GPUParticles" /E /R:1 /W:1 /NFL /NDL /NP /NJH /NJS >> "%LOG%" 2>&1
robocopy "%SRC%\SKSE\Plugins\GPUParticles" "%DST%\SKSE\Plugins\GPUParticles" /E /R:1 /W:1 /NFL /NDL /NP /NJH /NJS >> "%LOG%" 2>&1

>> "%LOG%" echo ===TREE===
dir /b /s "%DST%" >> "%LOG%" 2>&1
>> "%LOG%" echo GPUPARTICLES_ADDON_DONE
type "%LOG%"
exit /b 0
