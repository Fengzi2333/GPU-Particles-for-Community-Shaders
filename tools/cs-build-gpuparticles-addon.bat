@echo off
rem ============================================================
rem  Build the GPUParticles increment from the completed AIO tree.
rem  Base CS supplies unchanged core shaders/features. New opt-in
rem  Mesh surface helpers must travel with this DLL and feature.
rem  Existing outputs are moved aside, never permanently deleted.
rem ============================================================
setlocal
set "SRC=D:\Documents\SSEMod\NewMod\CommunityShaders\build\ALL\aio"
set "DST=D:\Documents\SSEMod\NewMod\CommunityShaders\build\ALL\gpuparticles-addon"
set "LOG=D:\Documents\SSEMod\NewMod\CommunityShaders\build\ALL\cs-build-gpuparticles-addon.log"
> "%LOG%" echo ===GPUPARTICLES_ADDON_BUILD===

if not exist "%SRC%\SKSE\Plugins\CommunityShaders.dll" goto MISSING_SOURCE
if not exist "%SRC%\Shaders\Features\GPUParticles.ini" goto MISSING_SOURCE
if not exist "%SRC%\Shaders\GPUParticles\MeshRenderVS.hlsl" goto MISSING_SOURCE
if not exist "%SRC%\Shaders\GPUParticles\MeshRenderPS.hlsl" goto MISSING_SOURCE
if not exist "%SRC%\Shaders\Common\SurfaceMetallicRoughness.hlsli" goto MISSING_SOURCE
if not exist "%SRC%\Shaders\GPUParticles\MeshDeferredVS.hlsl" goto MISSING_SOURCE
if not exist "%SRC%\Shaders\GPUParticles\MeshDeferredPS.hlsl" goto MISSING_SOURCE
if not exist "%SRC%\Shaders\GPUParticles\MeshDeferredDepthPS.hlsl" goto MISSING_SOURCE
if not exist "%SRC%\Shaders\GPUParticles\MeshMotionCaptureCS.hlsl" goto MISSING_SOURCE
if not exist "%SRC%\Shaders\GPUParticles\NativeContactPublishCS.hlsl" goto MISSING_SOURCE
fc /b "%SRC%\Shaders\Features\GPUParticles.ini" "%~dp0..\CommunityShaders\features\GPUParticles\Shaders\Features\GPUParticles.ini" >nul
if errorlevel 1 goto MISSING_SOURCE
fc /b "%SRC%\SKSE\Plugins\CommunityShaders.dll" "%~dp0..\CommunityShaders\build\ALL\Release\CommunityShaders.dll" >nul
if errorlevel 1 goto MISSING_SOURCE
rem Every reused-scene consumer must come from the same prepared shader tree.
for %%F in (NativeContactPublishCS.hlsl EmitCommon.hlsli EmitCS.hlsl ClearSlabCS.hlsl BatchCommon.hlsli EmitBatchedCS.hlsl SimulateBatchedCS.hlsl LightInjectCS.hlsl LightProxyBakeCS.hlsl ParticleSceneLightContract.hlsli MeshNativeReceiver.hlsli PointLighting.hlsli ParticleScreenSpaceBounceCS.hlsl ParticleSceneFog.hlsli ParticleMotion.hlsli RenderVS.hlsl RenderPS.hlsl RibbonRender.hlsli MeshRender.hlsli MeshRenderVS.hlsl MeshRenderPS.hlsl MeshSurfaceLighting.hlsli VolumeVS.hlsl VolumeBoxVS.hlsl VolumePS.hlsl VolumeFroxelCommon.hlsli VolumeFroxelInjectCS.hlsl VolumeFroxelLightCS.hlsl VolumeFroxelIntegrateCS.hlsl VolumeFroxelApplyPS.hlsl MotionVectorDebugPS.hlsl MeshRenderGeometry.hlsli MeshSunShadowVS.hlsl MeshSunShadowProbeCS.hlsl MeshShadowGeometry.hlsli TransmittanceSurface.hlsli TransmittanceSurfaceVS.hlsl TransmittanceSurfaceGS.hlsl TransmittanceSurfacePS.hlsl MeshEmissionAreaCS.hlsl MeshEmissionScanCS.hlsl MeshEmissionSmoothCS.hlsl MeshEmissionCaptureVS.hlsl) do (
    fc /b "%SRC%\Shaders\GPUParticles\%%F" "%~dp0..\CommunityShaders\features\GPUParticles\Shaders\GPUParticles\%%F" >nul
    if errorlevel 1 goto MISSING_SOURCE
)
rem The unchanged CS producers remain owned by the base feature packages.
for %%F in (gi.cs.hlsl common.hlsli) do (
    fc /b "%SRC%\Shaders\ScreenSpaceGI\%%F" "%~dp0..\CommunityShaders\features\Screen Space GI\Shaders\ScreenSpaceGI\%%F" >nul
    if errorlevel 1 goto MISSING_SOURCE
)
fc /b "%SRC%\Shaders\ExponentialHeightFog\ExponentialHeightFog.hlsli" "%~dp0..\CommunityShaders\features\Exponential Height Fog\Shaders\ExponentialHeightFog\ExponentialHeightFog.hlsli" >nul
if errorlevel 1 goto MISSING_SOURCE
for %%F in (MotionBlur.hlsli FrameBuffer.hlsli) do (
    fc /b "%SRC%\Shaders\Common\%%F" "%~dp0..\CommunityShaders\package\Shaders\Common\%%F" >nul
    if errorlevel 1 goto MISSING_SOURCE
)
if not exist "%SRC%\Shaders\GPUParticles\MeshSurfaceDepthMerge.hlsl" goto MISSING_SOURCE
if not exist "%SRC%\Shaders\Common\SurfaceComposition.hlsli" goto MISSING_SOURCE
if not exist "%SRC%\Shaders\Common\SurfaceCompositionBridge.hlsl" goto MISSING_SOURCE
fc /b "%SRC%\Shaders\Common\LightingVertexInterface.hlsli" "%~dp0..\CommunityShaders\package\Shaders\Common\LightingVertexInterface.hlsli" >nul
if errorlevel 1 goto MISSING_SOURCE
if not exist "%SRC%\Shaders\Common\LocalLightReceiver.hlsli" goto MISSING_SOURCE
if not exist "%SRC%\Shaders\Common\ShadowSampling.hlsli" goto MISSING_SOURCE
if not exist "%SRC%\Shaders\Common\GPUParticlesTransmittance.hlsli" goto MISSING_SOURCE
if not exist "%SRC%\Shaders\Common\GPUParticlesTransmittanceQuery.hlsli" goto MISSING_SOURCE
rem The particle point shader and native consumers must see the same cluster helper.
for %%F in (Common.hlsli LightLimitFix.hlsli ClusterCullingCS.hlsl) do (
    fc /b "%SRC%\Shaders\LightLimitFix\%%F" "%~dp0..\CommunityShaders\features\Light Limit Fix\Shaders\LightLimitFix\%%F" >nul
    if errorlevel 1 goto MISSING_SOURCE
)
fc /b "%SRC%\Shaders\Lighting.hlsl" "%~dp0..\CommunityShaders\package\Shaders\Lighting.hlsl" >nul
if errorlevel 1 goto MISSING_SOURCE
if not exist "%SRC%\Shaders\DeferredCompositeCS.hlsl" goto MISSING_SOURCE
if not exist "%SRC%\Shaders\SubsurfaceScattering\SeparableSSSCS.hlsl" goto MISSING_SOURCE
if not exist "%SRC%\Shaders\TerrainBlending\DepthBlend.hlsl" goto MISSING_SOURCE
call :CREATE_STAGE
if errorlevel 1 goto FAILED

robocopy "%SRC%\SKSE\Plugins" "%STAGE%\SKSE\Plugins" CommunityShaders.dll /R:1 /W:1 /NFL /NDL /NP /NJH /NJS >> "%LOG%" 2>&1
if errorlevel 8 goto FAILED
robocopy "%SRC%\Shaders\Features" "%STAGE%\Shaders\Features" GPUParticles.ini VolumetricShadows.ini /R:1 /W:1 /NFL /NDL /NP /NJH /NJS >> "%LOG%" 2>&1
if errorlevel 8 goto FAILED
robocopy "%SRC%\Shaders\GPUParticles" "%STAGE%\Shaders\GPUParticles" /E /R:1 /W:1 /NFL /NDL /NP /NJH /NJS >> "%LOG%" 2>&1
if errorlevel 8 goto FAILED
robocopy "%SRC%\Shaders\LightLimitFix" "%STAGE%\Shaders\LightLimitFix" Common.hlsli LightLimitFix.hlsli ClusterCullingCS.hlsl /R:1 /W:1 /NFL /NDL /NP /NJH /NJS >> "%LOG%" 2>&1
if errorlevel 8 goto FAILED
rem Native surface source and consumer adapters must match the DLL; default paths remain protected by the gate.
robocopy "%SRC%\Shaders\Common" "%STAGE%\Shaders\Common" SurfaceMetallicRoughness.hlsli SurfaceComposition.hlsli SurfaceCompositionBridge.hlsl LightingVertexInterface.hlsli LocalLightReceiver.hlsli ShadowSampling.hlsli GPUParticlesTransmittance.hlsli GPUParticlesTransmittanceQuery.hlsli /R:1 /W:1 /NFL /NDL /NP /NJH /NJS >> "%LOG%" 2>&1
if errorlevel 8 goto FAILED
robocopy "%SRC%\Shaders" "%STAGE%\Shaders" Lighting.hlsl DeferredCompositeCS.hlsl /R:1 /W:1 /NFL /NDL /NP /NJH /NJS >> "%LOG%" 2>&1
if errorlevel 8 goto FAILED
robocopy "%SRC%\Shaders\SubsurfaceScattering" "%STAGE%\Shaders\SubsurfaceScattering" SeparableSSSCS.hlsl SeparableSSS.hlsli Burley.hlsli /R:1 /W:1 /NFL /NDL /NP /NJH /NJS >> "%LOG%" 2>&1
if errorlevel 8 goto FAILED
robocopy "%SRC%\Shaders\TerrainBlending" "%STAGE%\Shaders\TerrainBlending" DepthBlend.hlsl /R:1 /W:1 /NFL /NDL /NP /NJH /NJS >> "%LOG%" 2>&1
if errorlevel 8 goto FAILED
rem Existing particle shadow helper and optional ESRAM downsample contract.
robocopy "%SRC%\Shaders\VolumetricShadows" "%STAGE%\Shaders\VolumetricShadows" VolumetricShadows.hlsli DownsampleShadowCS.hlsl /R:1 /W:1 /NFL /NDL /NP /NJH /NJS >> "%LOG%" 2>&1
if errorlevel 8 goto FAILED
robocopy "%SRC%\SKSE\Plugins\GPUParticles" "%STAGE%\SKSE\Plugins\GPUParticles" /E /R:1 /W:1 /NFL /NDL /NP /NJH /NJS >> "%LOG%" 2>&1
if errorlevel 8 goto FAILED
if not exist "%~dp0..\CommunityShaders\package\Scripts\Source\GPUParticles.psc" goto MISSING_SOURCE
robocopy "%~dp0..\CommunityShaders\package\Scripts\Source" "%STAGE%\Scripts\Source" GPUParticles.psc /R:1 /W:1 /NFL /NDL /NP /NJH /NJS >> "%LOG%" 2>&1
if errorlevel 8 goto FAILED
if not exist "%~dp0..\CommunityShaders\package\SKSE\Plugins\GPUParticles\Bindings\examples.json.example" goto MISSING_SOURCE
robocopy "%~dp0..\CommunityShaders\package\SKSE\Plugins\GPUParticles\Bindings" "%STAGE%\SKSE\Plugins\GPUParticles\Bindings" /E /R:1 /W:1 /NFL /NDL /NP /NJH /NJS >> "%LOG%" 2>&1
if errorlevel 8 goto FAILED
robocopy "%SRC%\SKSE\Plugins\CommunityShaders\Translations" "%STAGE%\SKSE\Plugins\CommunityShaders\Translations" en.json /R:1 /W:1 /NFL /NDL /NP /NJH /NJS >> "%LOG%" 2>&1
if errorlevel 8 goto FAILED
rem Leave the complete new tree available for an independent archive/check
rem when the conventional output directory cannot be renamed.
if /i "%~1"=="--stage-only" (
    >> "%LOG%" echo ADDON_STAGE=%STAGE%
    >> "%LOG%" echo ADDON_STAGE_EXIT=0
    type "%LOG%"
    exit /b 0
)
rem Publish only the complete staging tree. The previous official output
rem remains untouched throughout every fallible copy operation.
set "BACKUP_INDEX="
call :PRESERVE_PREVIOUS
if errorlevel 1 goto FAILED
move "%STAGE%" "%DST%" >> "%LOG%" 2>&1
if errorlevel 1 goto COMMIT_FAILED
>> "%LOG%" echo ===TREE===
dir /b /s "%DST%" >> "%LOG%" 2>&1
>> "%LOG%" echo GPUPARTICLES_ADDON_DONE
>> "%LOG%" echo ADDON_BUILD_EXIT=0
type "%LOG%"
exit /b 0

:MISSING_SOURCE
>> "%LOG%" echo MISSING_SRC_DLL_OR_MESH_SHADER
>> "%LOG%" echo Run tools\cs-build-aio.bat first; no previous output was touched.
goto FAILED

:COMMIT_FAILED
rem Best-effort non-destructive rollback if the final rename itself failed.
if defined BACKUP_INDEX if not exist "%DST%" move "%DST%.previous.%BACKUP_INDEX%" "%DST%" >> "%LOG%" 2>&1
:FAILED
if defined STAGE >> "%LOG%" echo UNPUBLISHED_STAGE=%STAGE%
>> "%LOG%" echo ADDON_BUILD_EXIT=1
type "%LOG%"
exit /b 1

:CREATE_STAGE
set "STAGE_INDEX=0"
:FIND_STAGE
set /a STAGE_INDEX+=1 >nul
if %STAGE_INDEX% GTR 100000 exit /b 1
set "STAGE=%DST%.staging.%STAGE_INDEX%"
if exist "%STAGE%" goto FIND_STAGE
mkdir "%STAGE%" >> "%LOG%" 2>&1
if errorlevel 1 exit /b 1
exit /b 0

:PRESERVE_PREVIOUS
if not exist "%DST%" exit /b 0
set "BACKUP_INDEX=0"
:FIND_BACKUP
set /a BACKUP_INDEX+=1 >nul
if %BACKUP_INDEX% GTR 100000 exit /b 1
if exist "%DST%.previous.%BACKUP_INDEX%" goto FIND_BACKUP
move "%DST%" "%DST%.previous.%BACKUP_INDEX%" >> "%LOG%" 2>&1
if errorlevel 1 exit /b 1
>> "%LOG%" echo PREVIOUS_ADDON=%DST%.previous.%BACKUP_INDEX%
exit /b 0
