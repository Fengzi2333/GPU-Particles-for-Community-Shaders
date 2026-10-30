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
rem Both feature inis: the GPUParticles one, and the volumetric shadows one,
rem whose shaders this package replaces (see below).
robocopy "%SRC%\Shaders\Features" "%DST%\Shaders\Features" GPUParticles.ini VolumetricShadows.ini /R:1 /W:1 /NFL /NDL /NP /NJH /NJS >> "%LOG%" 2>&1
robocopy "%SRC%\Shaders\GPUParticles" "%DST%\Shaders\GPUParticles" /E /R:1 /W:1 /NFL /NDL /NP /NJH /NJS >> "%LOG%" 2>&1
rem The volumetric shadow helper, and the downsample shader that reads the
rem OPTIONAL ESRAM shadow map. Both are part of the GPUParticles shadow path:
rem the GPUParticles shadow diagnostic reads the PRODUCTION's own decomposition
rem out of the helper (it was split in 1-13-0), and the production's sampler
rem reaches the map's second mip only with the fixed LOD range (1-13-4). The
rem downsample shader degrades to the main shadow map when the ESRAM map is
rem not there (1-13-4). Without these files the install would keep the base
rem Community Shaders' versions of them, and the shadow the particles are lit
rem by would not be the one this package measures.
robocopy "%SRC%\Shaders\VolumetricShadows" "%DST%\Shaders\VolumetricShadows" VolumetricShadows.hlsli DownsampleShadowCS.hlsl /R:1 /W:1 /NFL /NDL /NP /NJH /NJS >> "%LOG%" 2>&1
rem The feature ini of the volumetric shadows, so that the install visibly
rem carries the version of the shaders above.
robocopy "%SRC%\SKSE\Plugins\GPUParticles" "%DST%\SKSE\Plugins\GPUParticles" /E /R:1 /W:1 /NFL /NDL /NP /NJH /NJS >> "%LOG%" 2>&1
robocopy "%SRC%\SKSE\Plugins\CommunityShaders\Translations" "%DST%\SKSE\Plugins\CommunityShaders\Translations" en.json /R:1 /W:1 /NFL /NDL /NP /NJH /NJS >> "%LOG%" 2>&1

>> "%LOG%" echo ===TREE===
dir /b /s "%DST%" >> "%LOG%" 2>&1
>> "%LOG%" echo GPUPARTICLES_ADDON_DONE
type "%LOG%"
exit /b 0
