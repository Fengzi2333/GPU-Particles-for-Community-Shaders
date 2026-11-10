@echo off
rem ============================================================
rem  Standalone syntax check for the GPUParticles shaders.
rem
rem  Community Shaders compiles shaders at runtime (Util::CompileShader
rem  through the ShaderCache), so an HLSL error does not fail the C++
rem  build - it only shows up in game. This script runs fxc over each
rem  stage with the same include roots and shader profiles the runtime
rem  uses, which catches typos before a game launch.
rem
rem  Include order matters: the feature directory comes first so the
rem  working copies in features\...\Shaders win over the packaged ones
rem  under build\ALL\aio\Shaders. RenderPS.hlsl also pulls in a cross
rem  feature header (ExponentialHeightFog/ExponentialHeightFog.hlsli), so the
rem  packaged Shaders tree - which is what the game actually compiles against -
rem  has to be on the include path as well. package\Shaders only carries
rem  Common/Menu and would fail to resolve that include.
rem
rem  The stage list below must track the feature's real shader set: when a
rem  stage is added (EmitCS, added with the emission/pool rework) or removed,
rem  add its fxc invocation here as well and bump the feature ini
rem  (features\GPUParticles\Shaders\Features\GPUParticles.ini, [Info] Version)
rem  so that installs and packages visibly carry a different shader set - a
rem  DLL-only upgrade then fails loudly in Feature::Load instead of quietly
rem  missing a shader at runtime.
rem ============================================================
setlocal
cd /d "d:\Documents\SSEMod\NewMod\CommunityShaders"
set "LOG=d:\Documents\SSEMod\NewMod\_shader-check.log"
if not exist "build\ALL\l3a-regression" mkdir "build\ALL\l3a-regression"

set "FXC=fxc"
where fxc >nul 2>nul || set "FXC=C:\Program Files (x86)\Windows Kits\10\bin\10.0.26100.0\x64\fxc.exe"

echo === SHADER CHECK === > "%LOG%"
echo RUN=%DATE% %TIME% >> "%LOG%"
echo SRC=%CD% >> "%LOG%"
rem Record which fxc the checks below resolve to: an unquoted SDK path (the
rem fallback has spaces) used to abort every check with 9009 "not recognized",
rem which is easy to misread as a shader error. The invocations quote it now.
echo FXC=%FXC% >> "%LOG%"

"%FXC%" /nologo /T vs_5_0 /E main /I "features\GPUParticles\Shaders" /I "build\ALL\aio\Shaders" /Fo "build\ALL\l3a-regression\gp_check_vs.bin" "features\GPUParticles\Shaders\GPUParticles\RenderVS.hlsl" >> "%LOG%" 2>&1
echo RENDER_VS_EXIT=%ERRORLEVEL% >> "%LOG%"

rem Same file again with the compacted list indirection the culled draw path uses.
"%FXC%" /nologo /T vs_5_0 /E main /D GPUPARTICLES_VISIBLE_LIST=1 /I "features\GPUParticles\Shaders" /I "build\ALL\aio\Shaders" /Fo "build\ALL\l3a-regression\gp_check_vs_culled.bin" "features\GPUParticles\Shaders\GPUParticles\RenderVS.hlsl" >> "%LOG%" 2>&1
echo RENDER_VS_CULLED_EXIT=%ERRORLEVEL% >> "%LOG%"

rem Same file again with the depth sorted list the alpha and premultiplied draws use.
"%FXC%" /nologo /T vs_5_0 /E main /D GPUPARTICLES_SORTED_LIST=1 /I "features\GPUParticles\Shaders" /I "build\ALL\aio\Shaders" /Fo "build\ALL\l3a-regression\gp_check_vs_sorted.bin" "features\GPUParticles\Shaders\GPUParticles\RenderVS.hlsl" >> "%LOG%" 2>&1
echo RENDER_VS_SORTED_EXIT=%ERRORLEVEL% >> "%LOG%"

"%FXC%" /nologo /T ps_5_0 /E main /D PSHADER /I "features\GPUParticles\Shaders" /I "build\ALL\aio\Shaders" /Fo "build\ALL\l3a-regression\gp_check_ps.bin" "features\GPUParticles\Shaders\GPUParticles\RenderPS.hlsl" >> "%LOG%" 2>&1
echo RENDER_PS_EXIT=%ERRORLEVEL% >> "%LOG%"

rem Same file again with the premultiplied sprite output the Draw() loop selects for
rem emitters whose INI asks for BlendMode = Premultiplied. A define variant rather than a
rem new file, so the packaged shader set is unchanged and no feature ini bump is due -
rem but it still has to be covered here, because a typo inside that #ifdef would only
rem ever show up in game.
rem
rem PSHADER is what Util::CompileShader adds for a ps_5_0 target, and Common/Color.hlsli
rem only declares the lighting helpers (Color::DirectionalLight and the rest) when it is
rem set. The scene lighting pulls that header in, so the check has to declare it too -
rem otherwise the check fails on a header the game compiles fine.
"%FXC%" /nologo /T ps_5_0 /E main /D PSHADER /D GPUPARTICLES_PREMULTIPLIED=1 /I "features\GPUParticles\Shaders" /I "build\ALL\aio\Shaders" /Fo "build\ALL\l3a-regression\gp_check_ps_premult.bin" "features\GPUParticles\Shaders\GPUParticles\RenderPS.hlsl" >> "%LOG%" 2>&1
echo RENDER_PS_PREMULTIPLIED_EXIT=%ERRORLEVEL% >> "%LOG%"

rem The two clip probe variants. The probe publishes a fragment's position from the pixel
rem shader into a UAV, and a pixel shader that writes to a UAV costs the whole particle
rem pass its early-Z rejection - so the probe is a variant of its own and the shipping
rem draw binds the plain one. Both variants are checked here because a typo inside the
rem #ifdef would only ever show up in game, and because the DLL now asks for them.
"%FXC%" /nologo /T ps_5_0 /E main /D PSHADER /D GPUPARTICLES_CLIP_PROBE=1 /I "features\GPUParticles\Shaders" /I "build\ALL\aio\Shaders" /Fo "build\ALL\l3a-regression\gp_check_ps_probe.bin" "features\GPUParticles\Shaders\GPUParticles\RenderPS.hlsl" >> "%LOG%" 2>&1
echo RENDER_PS_PROBE_EXIT=%ERRORLEVEL% >> "%LOG%"

rem The skylighting variant. The probe visibility - the sky's visibility at the
rem particle's own position - is only compiled in with the skylighting feature's
rem define, so this is the only check that covers that code at all. The variant also
rem pulls in a cross feature header (Skylighting/Skylighting.hlsli), which the
rem packaged Shaders tree has to resolve.
rem
rem A define variant rather than a new file, so the packaged shader set is unchanged
rem and no feature ini bump is due for it.
"%FXC%" /nologo /T ps_5_0 /E main /D PSHADER /D SKYLIGHTING=1 /I "features\GPUParticles\Shaders" /I "build\ALL\aio\Shaders" /Fo "build\ALL\l3a-regression\gp_check_ps_skylighting.bin" "features\GPUParticles\Shaders\GPUParticles\RenderPS.hlsl" >> "%LOG%" 2>&1
echo RENDER_PS_SKYLIGHTING_EXIT=%ERRORLEVEL% >> "%LOG%"

rem The last variant is the one the game compiles when the SSGI, the volumetric
rem shadow and the skylighting features are ALL loaded: the screen space indirect
rem light, the shadow map and the probe visibility are only compiled in with their
rem feature's define, so this is the only check that covers that code at all. It
rem carries the premultiplied and the clip probe defines as well, because those two
rem do not touch the lighting.
"%FXC%" /nologo /T ps_5_0 /E main /D PSHADER /D SSGI=1 /D VOLUMETRIC_SHADOWS=1 /D SKYLIGHTING=1 /D GPUPARTICLES_PREMULTIPLIED=1 /D GPUPARTICLES_CLIP_PROBE=1 /I "features\GPUParticles\Shaders" /I "build\ALL\aio\Shaders" /Fo "build\ALL\l3a-regression\gp_check_ps_premult_probe.bin" "features\GPUParticles\Shaders\GPUParticles\RenderPS.hlsl" >> "%LOG%" 2>&1
echo RENDER_PS_PREMULTIPLIED_PROBE_EXIT=%ERRORLEVEL% >> "%LOG%"

"%FXC%" /nologo /T cs_5_0 /E main /I "features\GPUParticles\Shaders" /I "build\ALL\aio\Shaders" /Fo "build\ALL\l3a-regression\gp_check_cs.bin" "features\GPUParticles\Shaders\GPUParticles\SimulateCS.hlsl" >> "%LOG%" 2>&1
echo SIMULATE_CS_EXIT=%ERRORLEVEL% >> "%LOG%"

"%FXC%" /nologo /T cs_5_0 /E main /I "features\GPUParticles\Shaders" /I "build\ALL\aio\Shaders" /Fo "build\ALL\l3a-regression\gp_check_emit_cs.bin" "features\GPUParticles\Shaders\GPUParticles\EmitCS.hlsl" >> "%LOG%" 2>&1
echo EMIT_CS_EXIT=%ERRORLEVEL% >> "%LOG%"

"%FXC%" /nologo /T cs_5_0 /E main /I "features\GPUParticles\Shaders" /I "build\ALL\aio\Shaders" /Fo "build\ALL\l3a-regression\gp_check_cull_cs.bin" "features\GPUParticles\Shaders\GPUParticles\CullCS.hlsl" >> "%LOG%" 2>&1
echo CULL_CS_EXIT=%ERRORLEVEL% >> "%LOG%"

rem The four depth sort passes (docs/design/depth-sorting.md). They are separate files
rem rather than define variants of one, because each is a different stage of the same
rem algorithm and they share SortCommon.hlsli.
"%FXC%" /nologo /T cs_5_0 /E main /I "features\GPUParticles\Shaders" /I "build\ALL\aio\Shaders" /Fo "build\ALL\l3a-regression\gp_check_sort_build_cs.bin" "features\GPUParticles\Shaders\GPUParticles\SortBuildCS.hlsl" >> "%LOG%" 2>&1
echo SORT_BUILD_CS_EXIT=%ERRORLEVEL% >> "%LOG%"

"%FXC%" /nologo /T cs_5_0 /E main /I "features\GPUParticles\Shaders" /I "build\ALL\aio\Shaders" /Fo "build\ALL\l3a-regression\gp_check_sort_histogram_cs.bin" "features\GPUParticles\Shaders\GPUParticles\SortHistogramCS.hlsl" >> "%LOG%" 2>&1
echo SORT_HISTOGRAM_CS_EXIT=%ERRORLEVEL% >> "%LOG%"

"%FXC%" /nologo /T cs_5_0 /E main /I "features\GPUParticles\Shaders" /I "build\ALL\aio\Shaders" /Fo "build\ALL\l3a-regression\gp_check_sort_scan_cs.bin" "features\GPUParticles\Shaders\GPUParticles\SortScanCS.hlsl" >> "%LOG%" 2>&1
echo SORT_SCAN_CS_EXIT=%ERRORLEVEL% >> "%LOG%"

"%FXC%" /nologo /T cs_5_0 /E main /I "features\GPUParticles\Shaders" /I "build\ALL\aio\Shaders" /Fo "build\ALL\l3a-regression\gp_check_sort_scatter_cs.bin" "features\GPUParticles\Shaders\GPUParticles\SortScatterCS.hlsl" >> "%LOG%" 2>&1
echo SORT_SCATTER_CS_EXIT=%ERRORLEVEL% >> "%LOG%"

rem The fixed world anchor probe (one file, two stages). The pixel stage reads
rem the directional shadow light data at t98, which a vertex shader cannot
rem address, so the two halves of the file are selected by the stage define
rem Util::CompileShader adds (VSHADER / PSHADER). The probe publishes its
rem numbers into a UAV, so it is a pass of its own and never touches the
rem shipping particle draw.
"%FXC%" /nologo /T vs_5_0 /E main /D VSHADER /I "features\GPUParticles\Shaders" /I "build\ALL\aio\Shaders" /Fo "build\ALL\l3a-regression\gp_check_anchor_vs.bin" "features\GPUParticles\Shaders\GPUParticles\ShadowAnchorProbe.hlsl" >> "%LOG%" 2>&1
echo ANCHOR_PROBE_VS_EXIT=%ERRORLEVEL% >> "%LOG%"

"%FXC%" /nologo /T ps_5_0 /E main /D PSHADER /I "features\GPUParticles\Shaders" /I "build\ALL\aio\Shaders" /Fo "build\ALL\l3a-regression\gp_check_anchor_ps.bin" "features\GPUParticles\Shaders\GPUParticles\ShadowAnchorProbe.hlsl" >> "%LOG%" 2>&1
echo ANCHOR_PROBE_PS_EXIT=%ERRORLEVEL% >> "%LOG%"

"%FXC%" /nologo /T cs_5_0 /E main /I "features\GPUParticles\Shaders" /I "build\ALL\aio\Shaders" /Fo "build\ALL\l3a-regression\gp_check_utility_cs.bin" "features\GPUParticles\Shaders\GPUParticles\UtilityShadowProbeCS.hlsl" >> "%LOG%" 2>&1
echo UTILITY_SHADOW_PROBE_CS_EXIT=%ERRORLEVEL% >> "%LOG%"

rem L3a: IBL alone, with probes, and every runtime material/probe combination.
"%FXC%" /nologo /T ps_5_0 /E main /D PSHADER /D IBL /I "features\GPUParticles\Shaders" /I "features\IBL\Shaders" /I "build\ALL\aio\Shaders" /Fo "build\ALL\l3a-regression\gp_check_ibl.bin" "features\GPUParticles\Shaders\GPUParticles\RenderPS.hlsl" >> "%LOG%" 2>&1
echo RENDER_PS_IBL_EXIT=%ERRORLEVEL% >> "%LOG%"
"%FXC%" /nologo /T ps_5_0 /E main /D PSHADER /D IBL /D SKYLIGHTING /I "features\GPUParticles\Shaders" /I "features\IBL\Shaders" /I "build\ALL\aio\Shaders" /Fo "build\ALL\l3a-regression\gp_check_ibl_sky.bin" "features\GPUParticles\Shaders\GPUParticles\RenderPS.hlsl" >> "%LOG%" 2>&1
echo RENDER_PS_IBL_SKYLIGHTING_EXIT=%ERRORLEVEL% >> "%LOG%"
"%FXC%" /nologo /T ps_5_0 /E main /D PSHADER /D IBL /D SKYLIGHTING /D SSGI /D VOLUMETRIC_SHADOWS /I "features\GPUParticles\Shaders" /I "features\IBL\Shaders" /I "build\ALL\aio\Shaders" /Fo "build\ALL\l3a-regression\gp_check_ibl_all.bin" "features\GPUParticles\Shaders\GPUParticles\RenderPS.hlsl" >> "%LOG%" 2>&1
echo RENDER_PS_IBL_ALL_EXIT=%ERRORLEVEL% >> "%LOG%"
"%FXC%" /nologo /T ps_5_0 /E main /D PSHADER /D IBL /D SKYLIGHTING /D SSGI /D VOLUMETRIC_SHADOWS /D GPUPARTICLES_PREMULTIPLIED=1 /I "features\GPUParticles\Shaders" /I "features\IBL\Shaders" /I "build\ALL\aio\Shaders" /Fo "build\ALL\l3a-regression\gp_check_ibl_all_premult.bin" "features\GPUParticles\Shaders\GPUParticles\RenderPS.hlsl" >> "%LOG%" 2>&1
echo RENDER_PS_IBL_ALL_PREMULTIPLIED_EXIT=%ERRORLEVEL% >> "%LOG%"
"%FXC%" /nologo /T ps_5_0 /E main /D PSHADER /D IBL /D SKYLIGHTING /D SSGI /D VOLUMETRIC_SHADOWS /D GPUPARTICLES_CLIP_PROBE=1 /I "features\GPUParticles\Shaders" /I "features\IBL\Shaders" /I "build\ALL\aio\Shaders" /Fo "build\ALL\l3a-regression\gp_check_ibl_all_probe.bin" "features\GPUParticles\Shaders\GPUParticles\RenderPS.hlsl" >> "%LOG%" 2>&1
echo RENDER_PS_IBL_ALL_PROBE_EXIT=%ERRORLEVEL% >> "%LOG%"
"%FXC%" /nologo /T ps_5_0 /E main /D PSHADER /D IBL /D SKYLIGHTING /D SSGI /D VOLUMETRIC_SHADOWS /D GPUPARTICLES_PREMULTIPLIED=1 /D GPUPARTICLES_CLIP_PROBE=1 /I "features\GPUParticles\Shaders" /I "features\IBL\Shaders" /I "build\ALL\aio\Shaders" /Fo "build\ALL\l3a-regression\gp_check_ibl_all_premult_probe.bin" "features\GPUParticles\Shaders\GPUParticles\RenderPS.hlsl" >> "%LOG%" 2>&1
echo RENDER_PS_IBL_ALL_PREMULTIPLIED_PROBE_EXIT=%ERRORLEVEL% >> "%LOG%"

rem L3b: point results are unconditional VS/PS inputs, covered by all variants above.
if not exist "build\ALL\l3b-regression" mkdir "build\ALL\l3b-regression"
"%FXC%" /nologo /T cs_5_0 /E main /D COMPUTESHADER /I "features\GPUParticles\Shaders" /I "build\ALL\aio\Shaders" /Fo "build\ALL\l3b-regression\point_cs.bin" "features\GPUParticles\Shaders\GPUParticles\PointLightingCS.hlsl" >> "%LOG%" 2>&1
 echo POINT_LIGHTING_CS_EXIT=%ERRORLEVEL% >> "%LOG%"
"%FXC%" /nologo /T cs_5_0 /E main /D COMPUTESHADER /D INVERSE_SQUARE_LIGHTING /I "features\GPUParticles\Shaders" /I "build\ALL\aio\Shaders" /Fo "build\ALL\l3b-regression\point_isl_cs.bin" "features\GPUParticles\Shaders\GPUParticles\PointLightingCS.hlsl" >> "%LOG%" 2>&1
 echo POINT_LIGHTING_ISL_CS_EXIT=%ERRORLEVEL% >> "%LOG%"

rem Static volume stages: all 16 combinations of the four lighting defines.
"%FXC%" /nologo /T vs_5_0 /E main /I "features\GPUParticles\Shaders" /I "build\ALL\aio\Shaders" /Fo "build\ALL\l3a-regression\gp_volume_vs.bin" "features\GPUParticles\Shaders\GPUParticles\VolumeVS.hlsl" >> "%LOG%" 2>&1
echo VOLUME_VS_EXIT=%ERRORLEVEL% >> "%LOG%"
for %%A in (0 1) do for %%B in (0 1) do for %%C in (0 1) do for %%D in (0 1) do call :CHECK_VOLUME_PS %%A%%B%%C%%D %%A %%B %%C %%D

rem L4 production prototype: the shared runtime compiler now admits GS as well.
"%FXC%" /nologo /O3 /T vs_5_0 /E main /D VSHADER /I "features\GPUParticles\Shaders" /I "build\ALL\aio\Shaders" /Fo "build\ALL\l3a-regression\gp_transmittance_delta_vs.bin" "features\GPUParticles\Shaders\GPUParticles\TransmittanceDeltaVS.hlsl" >> "%LOG%" 2>&1
echo TRANSMITTANCE_DELTA_VS_EXIT=%ERRORLEVEL% >> "%LOG%"
"%FXC%" /nologo /O3 /T gs_5_0 /E main /D GEOMETRYSHADER /I "features\GPUParticles\Shaders" /I "build\ALL\aio\Shaders" /Fo "build\ALL\l3a-regression\gp_transmittance_delta_gs.bin" "features\GPUParticles\Shaders\GPUParticles\TransmittanceDeltaGS.hlsl" >> "%LOG%" 2>&1
echo TRANSMITTANCE_DELTA_GS_EXIT=%ERRORLEVEL% >> "%LOG%"
"%FXC%" /nologo /O3 /T ps_5_0 /E main /D PSHADER /I "features\GPUParticles\Shaders" /I "build\ALL\aio\Shaders" /Fo "build\ALL\l3a-regression\gp_transmittance_delta_ps.bin" "features\GPUParticles\Shaders\GPUParticles\TransmittanceDeltaPS.hlsl" >> "%LOG%" 2>&1
echo TRANSMITTANCE_DELTA_PS_EXIT=%ERRORLEVEL% >> "%LOG%"
"%FXC%" /nologo /O3 /T cs_5_0 /E main /D COMPUTESHADER /I "features\GPUParticles\Shaders" /I "build\ALL\aio\Shaders" /Fo "build\ALL\l3a-regression\gp_transmittance_prefix_cs.bin" "features\GPUParticles\Shaders\GPUParticles\TransmittancePrefixCS.hlsl" >> "%LOG%" 2>&1
echo TRANSMITTANCE_PREFIX_CS_EXIT=%ERRORLEVEL% >> "%LOG%"
rem Temporary capture is a define variant, not a new stage/version.
"%FXC%" /nologo /O3 /T cs_5_0 /E main /D COMPUTESHADER /D GPUPARTICLES_TRANSMITTANCE_CAPTURE=1 /I "features\GPUParticles\Shaders" /I "build\ALL\aio\Shaders" /Fo "build\ALL\l3a-regression\gp_transmittance_capture_cs.bin" "features\GPUParticles\Shaders\GPUParticles\TransmittancePrefixCS.hlsl" >> "%LOG%" 2>&1
echo TRANSMITTANCE_CAPTURE_CS_EXIT=%ERRORLEVEL% >> "%LOG%"
"%FXC%" /nologo /O3 /T cs_5_0 /E main /D COMPUTESHADER /D GPUPARTICLES_TRANSMITTANCE_CAPTURE=1 /D GPUPARTICLES_TRANSMITTANCE_CAPTURE_DENSITY=1 /I "features\GPUParticles\Shaders" /I "build\ALL\aio\Shaders" /Fo "build\ALL\l3a-regression\gp_capture_density.bin" "features\GPUParticles\Shaders\GPUParticles\TransmittancePrefixCS.hlsl" >> "%LOG%" 2>&1
echo TRANSMITTANCE_CAPTURE_DENSITY_CS_EXIT=%ERRORLEVEL% >> "%LOG%"
"%FXC%" /nologo /O3 /T cs_5_0 /E main /D COMPUTESHADER /D GPUPARTICLES_TRANSMITTANCE_CAPTURE=1 /D GPUPARTICLES_TRANSMITTANCE_CAPTURE_PIXEL=1 /I "features\GPUParticles\Shaders" /I "build\ALL\aio\Shaders" /Fo "build\ALL\l3a-regression\gp_capture_pixel.bin" "features\GPUParticles\Shaders\GPUParticles\TransmittancePrefixCS.hlsl" >> "%LOG%" 2>&1
echo TRANSMITTANCE_CAPTURE_PIXEL_CS_EXIT=%ERRORLEVEL% >> "%LOG%"
"%FXC%" /nologo /O3 /T ps_5_0 /E main /D PSHADER /D GPUPARTICLES_TRANSMITTANCE_CALIBRATION=1 /I "features\GPUParticles\Shaders" /I "build\ALL\aio\Shaders" /Fo "build\ALL\l3a-regression\gp_capture_calibration.bin" "features\GPUParticles\Shaders\GPUParticles\TransmittanceDiagnosticPS.hlsl" >> "%LOG%" 2>&1
echo TRANSMITTANCE_CALIBRATION_PS_EXIT=%ERRORLEVEL% >> "%LOG%"
"%FXC%" /nologo /O3 /T ps_5_0 /E main /D PSHADER /D GPUPARTICLES_TRANSMITTANCE_REPLAY=1 /I "features\GPUParticles\Shaders" /I "build\ALL\aio\Shaders" /Fo "build\ALL\l3a-regression\gp_replay_ps.bin" "features\GPUParticles\Shaders\GPUParticles\TransmittanceDeltaPS.hlsl" >> "%LOG%" 2>&1
echo TRANSMITTANCE_REPLAY_PS_EXIT=%ERRORLEVEL% >> "%LOG%"
"%FXC%" /nologo /O3 /T cs_5_0 /E main /D COMPUTESHADER /D GPUPARTICLES_TRANSMITTANCE_CAPTURE=1 /D GPUPARTICLES_TRANSMITTANCE_CAPTURE_REPLAY=1 /I "features\GPUParticles\Shaders" /I "build\ALL\aio\Shaders" /Fo "build\ALL\l3a-regression\gp_replay_reduction.bin" "features\GPUParticles\Shaders\GPUParticles\TransmittancePrefixCS.hlsl" >> "%LOG%" 2>&1
echo TRANSMITTANCE_REPLAY_REDUCTION_CS_EXIT=%ERRORLEVEL% >> "%LOG%"

rem L4 session-only diagnostic PS; reuses the existing VolumeVS.
"%FXC%" /nologo /O3 /T ps_5_0 /E main /D PSHADER /I "features\GPUParticles\Shaders" /I "build\ALL\aio\Shaders" /Fo "build\ALL\l3a-regression\gp_transmittance_diagnostic_ps.bin" "features\GPUParticles\Shaders\GPUParticles\TransmittanceDiagnosticPS.hlsl" >> "%LOG%" 2>&1
echo TRANSMITTANCE_DIAGNOSTIC_PS_EXIT=%ERRORLEVEL% >> "%LOG%"

echo === DONE === >> "%LOG%"
exit /b 0

:CHECK_VOLUME_PS
set "VOLUME_DEFINES="
if "%2" == "1" set "VOLUME_DEFINES=%VOLUME_DEFINES% /D IBL"
if "%3" == "1" set "VOLUME_DEFINES=%VOLUME_DEFINES% /D SKYLIGHTING"
if "%4" == "1" set "VOLUME_DEFINES=%VOLUME_DEFINES% /D SSGI"
if "%5" == "1" set "VOLUME_DEFINES=%VOLUME_DEFINES% /D VOLUMETRIC_SHADOWS"
"%FXC%" /nologo /T ps_5_0 /E main /D PSHADER %VOLUME_DEFINES% /I "features\GPUParticles\Shaders" /I "features\IBL\Shaders" /I "build\ALL\aio\Shaders" /Fo "build\ALL\l3a-regression\gp_volume_ps_%1.bin" "features\GPUParticles\Shaders\GPUParticles\VolumePS.hlsl" >> "%LOG%" 2>&1
echo VOLUME_PS_%1_EXIT=%ERRORLEVEL% >> "%LOG%"
exit /b 0
