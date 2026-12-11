@echo off
rem Default: dependency-aware incremental FXC check. --full forces the whole matrix.
rem --help / --jobs N / --filter MARKER / --list are handled by the Python runner.
python -B "%~dp0shader-check\shader_check.py" %*
exit /b %errorlevel%

rem SHADER_CHECK_STAGE_LIST_BEGIN
@echo off
rem ============================================================
rem  Standalone syntax check for the GPUParticles shaders.
rem
rem  Community Shaders compiles shaders at runtime (Util::CompileShader
rem  through the ShaderCache), so an HLSL error does not fail the C++
rem  build - it only shows up in game. This script runs fxc over each
rem  stage with the same include roots and shader profiles the runtime
rem  uses. FXC also searches the source file directory; runtime cannot.
rem  From NewMod root, also run
rem  tools\gpuparticles-regression\run_mesh_shader_include_probe.ps1
rem  for the Mesh bridge's actual Util::CustomInclude lookup contract.
rem
rem  Compile only current sources: GPUParticles, package\Shaders (Common and
rem  native Lighting/DeferredComposite), then the real cross-feature shader
rem  roots. Never use build\ALL\aio as an include fallback: it may be stale
rem  until prepare_shaders runs. The runner records FXC's active include
rem  closure for each concrete define set, including native surface consumers.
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

"%FXC%" /nologo /T vs_5_0 /E main /I "features\GPUParticles\Shaders" /I "package\Shaders" /I "features\IBL\Shaders" /I "features\Skylighting\Shaders" /I "features\Volumetric Shadows\Shaders" /I "features\Exponential Height Fog\Shaders" /I "features\Light Limit Fix\Shaders" /I "features\Inverse Square Lighting\Shaders" /I "features\Dynamic Cubemaps\Shaders" /I "features\Screen-Space Shadows\Shaders" /I "features\Terrain Shadows\Shaders" /I "features\Cloud Shadows\Shaders" /Fo "build\ALL\l3a-regression\gp_check_vs.bin" "features\GPUParticles\Shaders\GPUParticles\RenderVS.hlsl" >> "%LOG%" 2>&1
echo RENDER_VS_EXIT=%ERRORLEVEL% >> "%LOG%"

rem Same file again with the compacted list indirection the culled draw path uses.
"%FXC%" /nologo /T vs_5_0 /E main /D GPUPARTICLES_VISIBLE_LIST=1 /I "features\GPUParticles\Shaders" /I "package\Shaders" /I "features\IBL\Shaders" /I "features\Skylighting\Shaders" /I "features\Volumetric Shadows\Shaders" /I "features\Exponential Height Fog\Shaders" /I "features\Light Limit Fix\Shaders" /I "features\Inverse Square Lighting\Shaders" /I "features\Dynamic Cubemaps\Shaders" /I "features\Screen-Space Shadows\Shaders" /I "features\Terrain Shadows\Shaders" /I "features\Cloud Shadows\Shaders" /Fo "build\ALL\l3a-regression\gp_check_vs_culled.bin" "features\GPUParticles\Shaders\GPUParticles\RenderVS.hlsl" >> "%LOG%" 2>&1
echo RENDER_VS_CULLED_EXIT=%ERRORLEVEL% >> "%LOG%"

rem Same file again with the depth-sorted list used by Alpha (including legacy aliases).
"%FXC%" /nologo /T vs_5_0 /E main /D GPUPARTICLES_SORTED_LIST=1 /I "features\GPUParticles\Shaders" /I "package\Shaders" /I "features\IBL\Shaders" /I "features\Skylighting\Shaders" /I "features\Volumetric Shadows\Shaders" /I "features\Exponential Height Fog\Shaders" /I "features\Light Limit Fix\Shaders" /I "features\Inverse Square Lighting\Shaders" /I "features\Dynamic Cubemaps\Shaders" /I "features\Screen-Space Shadows\Shaders" /I "features\Terrain Shadows\Shaders" /I "features\Cloud Shadows\Shaders" /Fo "build\ALL\l3a-regression\gp_check_vs_sorted.bin" "features\GPUParticles\Shaders\GPUParticles\RenderVS.hlsl" >> "%LOG%" 2>&1
echo RENDER_VS_SORTED_EXIT=%ERRORLEVEL% >> "%LOG%"

rem Opt-in Cross geometry/state variants; culled is compile-only, never enabled.
"%FXC%" /nologo /T vs_5_0 /E main /D GPUPARTICLES_CROSS_BILLBOARD=1 /I "features\GPUParticles\Shaders" /I "package\Shaders" /I "features\IBL\Shaders" /I "features\Skylighting\Shaders" /I "features\Volumetric Shadows\Shaders" /I "features\Exponential Height Fog\Shaders" /I "features\Light Limit Fix\Shaders" /I "features\Inverse Square Lighting\Shaders" /I "features\Dynamic Cubemaps\Shaders" /I "features\Screen-Space Shadows\Shaders" /I "features\Terrain Shadows\Shaders" /I "features\Cloud Shadows\Shaders" /Fo "build\ALL\l3a-regression\gp_check_cross_vs.bin" "features\GPUParticles\Shaders\GPUParticles\RenderVS.hlsl" >> "%LOG%" 2>&1
echo CROSS_RENDER_VS_EXIT=%ERRORLEVEL% >> "%LOG%"
"%FXC%" /nologo /T vs_5_0 /E main /D GPUPARTICLES_CROSS_BILLBOARD=1 /D GPUPARTICLES_SORTED_LIST=1 /I "features\GPUParticles\Shaders" /I "package\Shaders" /I "features\IBL\Shaders" /I "features\Skylighting\Shaders" /I "features\Volumetric Shadows\Shaders" /I "features\Exponential Height Fog\Shaders" /I "features\Light Limit Fix\Shaders" /I "features\Inverse Square Lighting\Shaders" /I "features\Dynamic Cubemaps\Shaders" /I "features\Screen-Space Shadows\Shaders" /I "features\Terrain Shadows\Shaders" /I "features\Cloud Shadows\Shaders" /Fo "build\ALL\l3a-regression\gp_check_cross_vs_sorted.bin" "features\GPUParticles\Shaders\GPUParticles\RenderVS.hlsl" >> "%LOG%" 2>&1
echo CROSS_RENDER_VS_SORTED_EXIT=%ERRORLEVEL% >> "%LOG%"
"%FXC%" /nologo /T vs_5_0 /E main /D GPUPARTICLES_CROSS_BILLBOARD=1 /D GPUPARTICLES_VISIBLE_LIST=1 /I "features\GPUParticles\Shaders" /I "package\Shaders" /I "features\IBL\Shaders" /I "features\Skylighting\Shaders" /I "features\Volumetric Shadows\Shaders" /I "features\Exponential Height Fog\Shaders" /I "features\Light Limit Fix\Shaders" /I "features\Inverse Square Lighting\Shaders" /I "features\Dynamic Cubemaps\Shaders" /I "features\Screen-Space Shadows\Shaders" /I "features\Terrain Shadows\Shaders" /I "features\Cloud Shadows\Shaders" /Fo "build\ALL\l3a-regression\gp_check_cross_vs_culled.bin" "features\GPUParticles\Shaders\GPUParticles\RenderVS.hlsl" >> "%LOG%" 2>&1
echo CROSS_RENDER_VS_CULLED_EXIT=%ERRORLEVEL% >> "%LOG%"
"%FXC%" /nologo /T cs_5_0 /E main /D GPUPARTICLES_CROSS_BILLBOARD=1 /I "features\GPUParticles\Shaders" /I "package\Shaders" /I "features\IBL\Shaders" /I "features\Skylighting\Shaders" /I "features\Volumetric Shadows\Shaders" /I "features\Exponential Height Fog\Shaders" /I "features\Light Limit Fix\Shaders" /I "features\Inverse Square Lighting\Shaders" /I "features\Dynamic Cubemaps\Shaders" /I "features\Screen-Space Shadows\Shaders" /I "features\Terrain Shadows\Shaders" /I "features\Cloud Shadows\Shaders" /Fo "build\ALL\l3a-regression\gp_check_cross_emit.bin" "features\GPUParticles\Shaders\GPUParticles\EmitCS.hlsl" >> "%LOG%" 2>&1
echo CROSS_EMIT_CS_EXIT=%ERRORLEVEL% >> "%LOG%"
"%FXC%" /nologo /T cs_5_0 /E main /D GPUPARTICLES_CROSS_BILLBOARD=1 /I "features\GPUParticles\Shaders" /I "package\Shaders" /I "features\IBL\Shaders" /I "features\Skylighting\Shaders" /I "features\Volumetric Shadows\Shaders" /I "features\Exponential Height Fog\Shaders" /I "features\Light Limit Fix\Shaders" /I "features\Inverse Square Lighting\Shaders" /I "features\Dynamic Cubemaps\Shaders" /I "features\Screen-Space Shadows\Shaders" /I "features\Terrain Shadows\Shaders" /I "features\Cloud Shadows\Shaders" /Fo "build\ALL\l3a-regression\gp_check_cross_simulate.bin" "features\GPUParticles\Shaders\GPUParticles\SimulateCS.hlsl" >> "%LOG%" 2>&1
echo CROSS_SIMULATE_CS_EXIT=%ERRORLEVEL% >> "%LOG%"

"%FXC%" /nologo /T ps_5_0 /E main /D PSHADER /I "features\GPUParticles\Shaders" /I "package\Shaders" /I "features\IBL\Shaders" /I "features\Skylighting\Shaders" /I "features\Volumetric Shadows\Shaders" /I "features\Exponential Height Fog\Shaders" /I "features\Light Limit Fix\Shaders" /I "features\Inverse Square Lighting\Shaders" /I "features\Dynamic Cubemaps\Shaders" /I "features\Screen-Space Shadows\Shaders" /I "features\Terrain Shadows\Shaders" /I "features\Cloud Shadows\Shaders" /Fo "build\ALL\l3a-regression\gp_check_ps.bin" "features\GPUParticles\Shaders\GPUParticles\RenderPS.hlsl" >> "%LOG%" 2>&1
echo RENDER_PS_EXIT=%ERRORLEVEL% >> "%LOG%"

rem Alpha and Additive share the same PS output; the draw selects the blend state.
rem PSHADER is what Util::CompileShader adds so Common/Color.hlsli exposes its lighting helpers.
rem The clip probe writes a fragment's position to a UAV and costs early-Z rejection,
rem so it remains a separate shader and the shipping draw binds the plain one.
"%FXC%" /nologo /T ps_5_0 /E main /D PSHADER /D GPUPARTICLES_CLIP_PROBE=1 /I "features\GPUParticles\Shaders" /I "package\Shaders" /I "features\IBL\Shaders" /I "features\Skylighting\Shaders" /I "features\Volumetric Shadows\Shaders" /I "features\Exponential Height Fog\Shaders" /I "features\Light Limit Fix\Shaders" /I "features\Inverse Square Lighting\Shaders" /I "features\Dynamic Cubemaps\Shaders" /I "features\Screen-Space Shadows\Shaders" /I "features\Terrain Shadows\Shaders" /I "features\Cloud Shadows\Shaders" /Fo "build\ALL\l3a-regression\gp_check_ps_probe.bin" "features\GPUParticles\Shaders\GPUParticles\RenderPS.hlsl" >> "%LOG%" 2>&1
echo RENDER_PS_PROBE_EXIT=%ERRORLEVEL% >> "%LOG%"

rem The skylighting variant. The probe visibility - the sky's visibility at the
rem particle's own position - is only compiled in with the skylighting feature's
rem define, so this is the only check that covers that code at all. The variant also
rem pulls in a cross feature header (Skylighting/Skylighting.hlsli), resolved
rem from features\Skylighting\Shaders rather than an earlier package.
rem
rem A define variant rather than a new file, so the packaged shader set is unchanged
rem and no feature ini bump is due for it.
"%FXC%" /nologo /T ps_5_0 /E main /D PSHADER /D SKYLIGHTING=1 /I "features\GPUParticles\Shaders" /I "package\Shaders" /I "features\IBL\Shaders" /I "features\Skylighting\Shaders" /I "features\Volumetric Shadows\Shaders" /I "features\Exponential Height Fog\Shaders" /I "features\Light Limit Fix\Shaders" /I "features\Inverse Square Lighting\Shaders" /I "features\Dynamic Cubemaps\Shaders" /I "features\Screen-Space Shadows\Shaders" /I "features\Terrain Shadows\Shaders" /I "features\Cloud Shadows\Shaders" /Fo "build\ALL\l3a-regression\gp_check_ps_skylighting.bin" "features\GPUParticles\Shaders\GPUParticles\RenderPS.hlsl" >> "%LOG%" 2>&1
echo RENDER_PS_SKYLIGHTING_EXIT=%ERRORLEVEL% >> "%LOG%"

rem The clip probe with SSGI, volumetric shadows and skylighting, but without IBL.
"%FXC%" /nologo /T ps_5_0 /E main /D PSHADER /D SSGI=1 /D VOLUMETRIC_SHADOWS=1 /D SKYLIGHTING=1 /D GPUPARTICLES_CLIP_PROBE=1 /I "features\GPUParticles\Shaders" /I "package\Shaders" /I "features\IBL\Shaders" /I "features\Skylighting\Shaders" /I "features\Volumetric Shadows\Shaders" /I "features\Exponential Height Fog\Shaders" /I "features\Light Limit Fix\Shaders" /I "features\Inverse Square Lighting\Shaders" /I "features\Dynamic Cubemaps\Shaders" /I "features\Screen-Space Shadows\Shaders" /I "features\Terrain Shadows\Shaders" /I "features\Cloud Shadows\Shaders" /Fo "build\ALL\l3a-regression\gp_check_ps_lighting_probe.bin" "features\GPUParticles\Shaders\GPUParticles\RenderPS.hlsl" >> "%LOG%" 2>&1
echo RENDER_PS_SSGI_VOLUMETRIC_SHADOWS_SKYLIGHTING_PROBE_EXIT=%ERRORLEVEL% >> "%LOG%"

"%FXC%" /nologo /T cs_5_0 /E main /I "features\GPUParticles\Shaders" /I "package\Shaders" /I "features\IBL\Shaders" /I "features\Skylighting\Shaders" /I "features\Volumetric Shadows\Shaders" /I "features\Exponential Height Fog\Shaders" /I "features\Light Limit Fix\Shaders" /I "features\Inverse Square Lighting\Shaders" /I "features\Dynamic Cubemaps\Shaders" /I "features\Screen-Space Shadows\Shaders" /I "features\Terrain Shadows\Shaders" /I "features\Cloud Shadows\Shaders" /Fo "build\ALL\l3a-regression\gp_check_cs.bin" "features\GPUParticles\Shaders\GPUParticles\SimulateCS.hlsl" >> "%LOG%" 2>&1
echo SIMULATE_CS_EXIT=%ERRORLEVEL% >> "%LOG%"

"%FXC%" /nologo /T cs_5_0 /E main /I "features\GPUParticles\Shaders" /I "package\Shaders" /I "features\IBL\Shaders" /I "features\Skylighting\Shaders" /I "features\Volumetric Shadows\Shaders" /I "features\Exponential Height Fog\Shaders" /I "features\Light Limit Fix\Shaders" /I "features\Inverse Square Lighting\Shaders" /I "features\Dynamic Cubemaps\Shaders" /I "features\Screen-Space Shadows\Shaders" /I "features\Terrain Shadows\Shaders" /I "features\Cloud Shadows\Shaders" /Fo "build\ALL\l3a-regression\gp_check_emit_cs.bin" "features\GPUParticles\Shaders\GPUParticles\EmitCS.hlsl" >> "%LOG%" 2>&1
echo EMIT_CS_EXIT=%ERRORLEVEL% >> "%LOG%"

"%FXC%" /nologo /T cs_5_0 /E main /I "features\GPUParticles\Shaders" /I "package\Shaders" /Fo "build\ALL\l3a-regression\gp_check_clear_slab_cs.bin" "features\GPUParticles\Shaders\GPUParticles\ClearSlabCS.hlsl" >> "%LOG%" 2>&1
echo CLEAR_SLAB_CS_EXIT=%ERRORLEVEL% >> "%LOG%"

"%FXC%" /nologo /T cs_5_0 /E main /I "features\GPUParticles\Shaders" /I "package\Shaders" /Fo "build\ALL\l3a-regression\gp_check_emit_batched_cs.bin" "features\GPUParticles\Shaders\GPUParticles\EmitBatchedCS.hlsl" >> "%LOG%" 2>&1
echo EMIT_BATCHED_CS_EXIT=%ERRORLEVEL% >> "%LOG%"

"%FXC%" /nologo /T cs_5_0 /E main /D GPUPARTICLES_CROSS_BILLBOARD=1 /I "features\GPUParticles\Shaders" /I "package\Shaders" /Fo "build\ALL\l3a-regression\gp_check_emit_batched_cross_cs.bin" "features\GPUParticles\Shaders\GPUParticles\EmitBatchedCS.hlsl" >> "%LOG%" 2>&1
echo EMIT_BATCHED_CROSS_CS_EXIT=%ERRORLEVEL% >> "%LOG%"

"%FXC%" /nologo /T cs_5_0 /E main /D GPUPARTICLES_MESH=1 /I "features\GPUParticles\Shaders" /I "package\Shaders" /Fo "build\ALL\l3a-regression\gp_check_emit_batched_mesh_cs.bin" "features\GPUParticles\Shaders\GPUParticles\EmitBatchedCS.hlsl" >> "%LOG%" 2>&1
echo EMIT_BATCHED_MESH_CS_EXIT=%ERRORLEVEL% >> "%LOG%"

"%FXC%" /nologo /T cs_5_0 /E main /I "features\GPUParticles\Shaders" /I "package\Shaders" /Fo "build\ALL\l3a-regression\gp_check_simulate_batched_cs.bin" "features\GPUParticles\Shaders\GPUParticles\SimulateBatchedCS.hlsl" >> "%LOG%" 2>&1
echo SIMULATE_BATCHED_CS_EXIT=%ERRORLEVEL% >> "%LOG%"

"%FXC%" /nologo /T cs_5_0 /E main /D GPUPARTICLES_CROSS_BILLBOARD=1 /I "features\GPUParticles\Shaders" /I "package\Shaders" /Fo "build\ALL\l3a-regression\gp_check_simulate_batched_cross_cs.bin" "features\GPUParticles\Shaders\GPUParticles\SimulateBatchedCS.hlsl" >> "%LOG%" 2>&1
echo SIMULATE_BATCHED_CROSS_CS_EXIT=%ERRORLEVEL% >> "%LOG%"

"%FXC%" /nologo /T cs_5_0 /E main /D GPUPARTICLES_MESH=1 /I "features\GPUParticles\Shaders" /I "package\Shaders" /Fo "build\ALL\l3a-regression\gp_check_simulate_batched_mesh_cs.bin" "features\GPUParticles\Shaders\GPUParticles\SimulateBatchedCS.hlsl" >> "%LOG%" 2>&1
echo SIMULATE_BATCHED_MESH_CS_EXIT=%ERRORLEVEL% >> "%LOG%"

"%FXC%" /nologo /T vs_5_0 /E main /D GPUPARTICLES_BATCHED_SLABS=1 /I "features\GPUParticles\Shaders" /I "package\Shaders" /I "features\Light Limit Fix\Shaders" /Fo "build\ALL\l3a-regression\gp_check_vs_batched_slabs.bin" "features\GPUParticles\Shaders\GPUParticles\RenderVS.hlsl" >> "%LOG%" 2>&1
echo RENDER_VS_BATCHED_SLABS_EXIT=%ERRORLEVEL% >> "%LOG%"

"%FXC%" /nologo /T cs_5_0 /E main /I "features\GPUParticles\Shaders" /Fo "build\ALL\l3a-regression\gp_check_mesh_emission_area_cs.bin" "features\GPUParticles\Shaders\GPUParticles\MeshEmissionAreaCS.hlsl" >> "%LOG%" 2>&1
echo MESH_EMISSION_AREA_CS_EXIT=%ERRORLEVEL% >> "%LOG%"

"%FXC%" /nologo /T cs_5_0 /E ScanBlocks /I "features\GPUParticles\Shaders" /Fo "build\ALL\l3a-regression\gp_check_mesh_emission_scan_blocks_cs.bin" "features\GPUParticles\Shaders\GPUParticles\MeshEmissionScanCS.hlsl" >> "%LOG%" 2>&1
echo MESH_EMISSION_SCAN_BLOCKS_CS_EXIT=%ERRORLEVEL% >> "%LOG%"

"%FXC%" /nologo /T cs_5_0 /E AddBlockOffsets /I "features\GPUParticles\Shaders" /Fo "build\ALL\l3a-regression\gp_check_mesh_emission_add_offsets_cs.bin" "features\GPUParticles\Shaders\GPUParticles\MeshEmissionScanCS.hlsl" >> "%LOG%" 2>&1
echo MESH_EMISSION_ADD_OFFSETS_CS_EXIT=%ERRORLEVEL% >> "%LOG%"

"%FXC%" /nologo /T vs_5_0 /E main /I "features\GPUParticles\Shaders" /I "package\Shaders" /Fo "build\ALL\l3a-regression\gp_check_mesh_emission_capture_vs.bin" "features\GPUParticles\Shaders\GPUParticles\MeshEmissionCaptureVS.hlsl" >> "%LOG%" 2>&1
echo MESH_EMISSION_CAPTURE_VS_EXIT=%ERRORLEVEL% >> "%LOG%"

"%FXC%" /nologo /T vs_5_0 /E main /D SKINNED=1 /I "features\GPUParticles\Shaders" /I "package\Shaders" /Fo "build\ALL\l3a-regression\gp_check_mesh_emission_capture_skinned_vs.bin" "features\GPUParticles\Shaders\GPUParticles\MeshEmissionCaptureVS.hlsl" >> "%LOG%" 2>&1
echo MESH_EMISSION_CAPTURE_SKINNED_VS_EXIT=%ERRORLEVEL% >> "%LOG%"

"%FXC%" /nologo /T vs_5_0 /E main /D SKINNED=1 /D VC=1 /I "features\GPUParticles\Shaders" /I "package\Shaders" /Fo "build\ALL\l3a-regression\gp_check_mesh_emission_capture_skinned_vc_vs.bin" "features\GPUParticles\Shaders\GPUParticles\MeshEmissionCaptureVS.hlsl" >> "%LOG%" 2>&1
echo MESH_EMISSION_CAPTURE_SKINNED_VC_VS_EXIT=%ERRORLEVEL% >> "%LOG%"

"%FXC%" /nologo /T vs_5_0 /E main /D SKINNED=1 /D MODELSPACENORMALS=1 /I "features\GPUParticles\Shaders" /I "package\Shaders" /Fo "build\ALL\l3a-regression\gp_check_mesh_emission_capture_skinned_msn_vs.bin" "features\GPUParticles\Shaders\GPUParticles\MeshEmissionCaptureVS.hlsl" >> "%LOG%" 2>&1
echo MESH_EMISSION_CAPTURE_SKINNED_MSN_VS_EXIT=%ERRORLEVEL% >> "%LOG%"

"%FXC%" /nologo /T vs_5_0 /E main /D SKINNED=1 /D MODELSPACENORMALS=1 /D VC=1 /I "features\GPUParticles\Shaders" /I "package\Shaders" /Fo "build\ALL\l3a-regression\gp_check_mesh_emission_capture_skinned_msn_vc_vs.bin" "features\GPUParticles\Shaders\GPUParticles\MeshEmissionCaptureVS.hlsl" >> "%LOG%" 2>&1
echo MESH_EMISSION_CAPTURE_SKINNED_MSN_VC_VS_EXIT=%ERRORLEVEL% >> "%LOG%"
"%FXC%" /nologo /T cs_5_0 /E AccumulateNormals /I "features\GPUParticles\Shaders" /I "package\Shaders" /Fo "build\ALL\l3a-regression\gp_check_mesh_emission_smooth_accum_cs.bin" "features\GPUParticles\Shaders\GPUParticles\MeshEmissionSmoothCS.hlsl" >> "%LOG%" 2>&1
echo MESH_EMISSION_SMOOTH_ACCUM_CS_EXIT=%ERRORLEVEL% >> "%LOG%"

"%FXC%" /nologo /T cs_5_0 /E main /I "features\GPUParticles\Shaders" /I "package\Shaders" /I "features\IBL\Shaders" /I "features\Skylighting\Shaders" /I "features\Volumetric Shadows\Shaders" /I "features\Exponential Height Fog\Shaders" /I "features\Light Limit Fix\Shaders" /I "features\Inverse Square Lighting\Shaders" /I "features\Dynamic Cubemaps\Shaders" /I "features\Screen-Space Shadows\Shaders" /I "features\Terrain Shadows\Shaders" /I "features\Cloud Shadows\Shaders" /Fo "build\ALL\l3a-regression\gp_check_cull_cs.bin" "features\GPUParticles\Shaders\GPUParticles\CullCS.hlsl" >> "%LOG%" 2>&1
echo CULL_CS_EXIT=%ERRORLEVEL% >> "%LOG%"

rem The four depth sort passes (docs/design/depth-sorting.md). They are separate files
rem rather than define variants of one, because each is a different stage of the same
rem algorithm and they share SortCommon.hlsli.
"%FXC%" /nologo /T cs_5_0 /E main /I "features\GPUParticles\Shaders" /I "package\Shaders" /I "features\IBL\Shaders" /I "features\Skylighting\Shaders" /I "features\Volumetric Shadows\Shaders" /I "features\Exponential Height Fog\Shaders" /I "features\Light Limit Fix\Shaders" /I "features\Inverse Square Lighting\Shaders" /I "features\Dynamic Cubemaps\Shaders" /I "features\Screen-Space Shadows\Shaders" /I "features\Terrain Shadows\Shaders" /I "features\Cloud Shadows\Shaders" /Fo "build\ALL\l3a-regression\gp_check_sort_build_cs.bin" "features\GPUParticles\Shaders\GPUParticles\SortBuildCS.hlsl" >> "%LOG%" 2>&1
echo SORT_BUILD_CS_EXIT=%ERRORLEVEL% >> "%LOG%"

"%FXC%" /nologo /T cs_5_0 /E main /D GPUPARTICLES_BATCHED_SORT=1 /I "features\GPUParticles\Shaders" /I "package\Shaders" /I "features\IBL\Shaders" /I "features\Skylighting\Shaders" /I "features\Volumetric Shadows\Shaders" /I "features\Exponential Height Fog\Shaders" /I "features\Light Limit Fix\Shaders" /I "features\Inverse Square Lighting\Shaders" /I "features\Dynamic Cubemaps\Shaders" /I "features\Screen-Space Shadows\Shaders" /I "features\Terrain Shadows\Shaders" /I "features\Cloud Shadows\Shaders" /Fo "build\ALL\l3a-regression\gp_check_sort_build_batched_cs.bin" "features\GPUParticles\Shaders\GPUParticles\SortBuildCS.hlsl" >> "%LOG%" 2>&1
echo SORT_BUILD_BATCHED_CS_EXIT=%ERRORLEVEL% >> "%LOG%"

"%FXC%" /nologo /T cs_5_0 /E main /I "features\GPUParticles\Shaders" /I "package\Shaders" /I "features\IBL\Shaders" /I "features\Skylighting\Shaders" /I "features\Volumetric Shadows\Shaders" /I "features\Exponential Height Fog\Shaders" /I "features\Light Limit Fix\Shaders" /I "features\Inverse Square Lighting\Shaders" /I "features\Dynamic Cubemaps\Shaders" /I "features\Screen-Space Shadows\Shaders" /I "features\Terrain Shadows\Shaders" /I "features\Cloud Shadows\Shaders" /Fo "build\ALL\l3a-regression\gp_check_sort_histogram_cs.bin" "features\GPUParticles\Shaders\GPUParticles\SortHistogramCS.hlsl" >> "%LOG%" 2>&1
echo SORT_HISTOGRAM_CS_EXIT=%ERRORLEVEL% >> "%LOG%"

"%FXC%" /nologo /T cs_5_0 /E main /I "features\GPUParticles\Shaders" /I "package\Shaders" /I "features\IBL\Shaders" /I "features\Skylighting\Shaders" /I "features\Volumetric Shadows\Shaders" /I "features\Exponential Height Fog\Shaders" /I "features\Light Limit Fix\Shaders" /I "features\Inverse Square Lighting\Shaders" /I "features\Dynamic Cubemaps\Shaders" /I "features\Screen-Space Shadows\Shaders" /I "features\Terrain Shadows\Shaders" /I "features\Cloud Shadows\Shaders" /Fo "build\ALL\l3a-regression\gp_check_sort_scan_cs.bin" "features\GPUParticles\Shaders\GPUParticles\SortScanCS.hlsl" >> "%LOG%" 2>&1
echo SORT_SCAN_CS_EXIT=%ERRORLEVEL% >> "%LOG%"

"%FXC%" /nologo /T cs_5_0 /E main /I "features\GPUParticles\Shaders" /I "package\Shaders" /I "features\IBL\Shaders" /I "features\Skylighting\Shaders" /I "features\Volumetric Shadows\Shaders" /I "features\Exponential Height Fog\Shaders" /I "features\Light Limit Fix\Shaders" /I "features\Inverse Square Lighting\Shaders" /I "features\Dynamic Cubemaps\Shaders" /I "features\Screen-Space Shadows\Shaders" /I "features\Terrain Shadows\Shaders" /I "features\Cloud Shadows\Shaders" /Fo "build\ALL\l3a-regression\gp_check_sort_scatter_cs.bin" "features\GPUParticles\Shaders\GPUParticles\SortScatterCS.hlsl" >> "%LOG%" 2>&1
echo SORT_SCATTER_CS_EXIT=%ERRORLEVEL% >> "%LOG%"

rem The fixed world anchor probe (one file, two stages). The pixel stage reads
rem the directional shadow light data at t98, which a vertex shader cannot
rem address, so the two halves of the file are selected by the stage define
rem Util::CompileShader adds (VSHADER / PSHADER). The probe publishes its
rem numbers into a UAV, so it is a pass of its own and never touches the
rem shipping particle draw.
"%FXC%" /nologo /T vs_5_0 /E main /D VSHADER /I "features\GPUParticles\Shaders" /I "package\Shaders" /I "features\IBL\Shaders" /I "features\Skylighting\Shaders" /I "features\Volumetric Shadows\Shaders" /I "features\Exponential Height Fog\Shaders" /I "features\Light Limit Fix\Shaders" /I "features\Inverse Square Lighting\Shaders" /I "features\Dynamic Cubemaps\Shaders" /I "features\Screen-Space Shadows\Shaders" /I "features\Terrain Shadows\Shaders" /I "features\Cloud Shadows\Shaders" /Fo "build\ALL\l3a-regression\gp_check_anchor_vs.bin" "features\GPUParticles\Shaders\GPUParticles\ShadowAnchorProbe.hlsl" >> "%LOG%" 2>&1
echo ANCHOR_PROBE_VS_EXIT=%ERRORLEVEL% >> "%LOG%"

"%FXC%" /nologo /T ps_5_0 /E main /D PSHADER /I "features\GPUParticles\Shaders" /I "package\Shaders" /I "features\IBL\Shaders" /I "features\Skylighting\Shaders" /I "features\Volumetric Shadows\Shaders" /I "features\Exponential Height Fog\Shaders" /I "features\Light Limit Fix\Shaders" /I "features\Inverse Square Lighting\Shaders" /I "features\Dynamic Cubemaps\Shaders" /I "features\Screen-Space Shadows\Shaders" /I "features\Terrain Shadows\Shaders" /I "features\Cloud Shadows\Shaders" /Fo "build\ALL\l3a-regression\gp_check_anchor_ps.bin" "features\GPUParticles\Shaders\GPUParticles\ShadowAnchorProbe.hlsl" >> "%LOG%" 2>&1
echo ANCHOR_PROBE_PS_EXIT=%ERRORLEVEL% >> "%LOG%"

"%FXC%" /nologo /T cs_5_0 /E main /I "features\GPUParticles\Shaders" /I "package\Shaders" /I "features\IBL\Shaders" /I "features\Skylighting\Shaders" /I "features\Volumetric Shadows\Shaders" /I "features\Exponential Height Fog\Shaders" /I "features\Light Limit Fix\Shaders" /I "features\Inverse Square Lighting\Shaders" /I "features\Dynamic Cubemaps\Shaders" /I "features\Screen-Space Shadows\Shaders" /I "features\Terrain Shadows\Shaders" /I "features\Cloud Shadows\Shaders" /Fo "build\ALL\l3a-regression\gp_check_utility_cs.bin" "features\GPUParticles\Shaders\GPUParticles\UtilityShadowProbeCS.hlsl" >> "%LOG%" 2>&1
echo UTILITY_SHADOW_PROBE_CS_EXIT=%ERRORLEVEL% >> "%LOG%"

rem L3a: IBL alone, with probes, and every runtime material/probe combination.
"%FXC%" /nologo /T ps_5_0 /E main /D PSHADER /D IBL /I "features\GPUParticles\Shaders" /I "package\Shaders" /I "features\IBL\Shaders" /I "features\Skylighting\Shaders" /I "features\Volumetric Shadows\Shaders" /I "features\Exponential Height Fog\Shaders" /I "features\Light Limit Fix\Shaders" /I "features\Inverse Square Lighting\Shaders" /I "features\Dynamic Cubemaps\Shaders" /I "features\Screen-Space Shadows\Shaders" /I "features\Terrain Shadows\Shaders" /I "features\Cloud Shadows\Shaders" /Fo "build\ALL\l3a-regression\gp_check_ibl.bin" "features\GPUParticles\Shaders\GPUParticles\RenderPS.hlsl" >> "%LOG%" 2>&1
echo RENDER_PS_IBL_EXIT=%ERRORLEVEL% >> "%LOG%"
"%FXC%" /nologo /T ps_5_0 /E main /D PSHADER /D IBL /D SKYLIGHTING /I "features\GPUParticles\Shaders" /I "package\Shaders" /I "features\IBL\Shaders" /I "features\Skylighting\Shaders" /I "features\Volumetric Shadows\Shaders" /I "features\Exponential Height Fog\Shaders" /I "features\Light Limit Fix\Shaders" /I "features\Inverse Square Lighting\Shaders" /I "features\Dynamic Cubemaps\Shaders" /I "features\Screen-Space Shadows\Shaders" /I "features\Terrain Shadows\Shaders" /I "features\Cloud Shadows\Shaders" /Fo "build\ALL\l3a-regression\gp_check_ibl_sky.bin" "features\GPUParticles\Shaders\GPUParticles\RenderPS.hlsl" >> "%LOG%" 2>&1
echo RENDER_PS_IBL_SKYLIGHTING_EXIT=%ERRORLEVEL% >> "%LOG%"
"%FXC%" /nologo /T ps_5_0 /E main /D PSHADER /D IBL /D SKYLIGHTING /D SSGI /D VOLUMETRIC_SHADOWS /I "features\GPUParticles\Shaders" /I "package\Shaders" /I "features\IBL\Shaders" /I "features\Skylighting\Shaders" /I "features\Volumetric Shadows\Shaders" /I "features\Exponential Height Fog\Shaders" /I "features\Light Limit Fix\Shaders" /I "features\Inverse Square Lighting\Shaders" /I "features\Dynamic Cubemaps\Shaders" /I "features\Screen-Space Shadows\Shaders" /I "features\Terrain Shadows\Shaders" /I "features\Cloud Shadows\Shaders" /Fo "build\ALL\l3a-regression\gp_check_ibl_all.bin" "features\GPUParticles\Shaders\GPUParticles\RenderPS.hlsl" >> "%LOG%" 2>&1
echo RENDER_PS_IBL_ALL_EXIT=%ERRORLEVEL% >> "%LOG%"
"%FXC%" /nologo /T ps_5_0 /E main /D PSHADER /D IBL /D SKYLIGHTING /D SSGI /D VOLUMETRIC_SHADOWS /D GPUPARTICLES_CLIP_PROBE=1 /I "features\GPUParticles\Shaders" /I "package\Shaders" /I "features\IBL\Shaders" /I "features\Skylighting\Shaders" /I "features\Volumetric Shadows\Shaders" /I "features\Exponential Height Fog\Shaders" /I "features\Light Limit Fix\Shaders" /I "features\Inverse Square Lighting\Shaders" /I "features\Dynamic Cubemaps\Shaders" /I "features\Screen-Space Shadows\Shaders" /I "features\Terrain Shadows\Shaders" /I "features\Cloud Shadows\Shaders" /Fo "build\ALL\l3a-regression\gp_check_ibl_all_probe.bin" "features\GPUParticles\Shaders\GPUParticles\RenderPS.hlsl" >> "%LOG%" 2>&1
echo RENDER_PS_IBL_ALL_PROBE_EXIT=%ERRORLEVEL% >> "%LOG%"

rem L3b-proxy: dual-bucket 3D light proxy bake variants (scene + particle, with/without ISL).
if not exist "build\ALL\l3b-regression" mkdir "build\ALL\l3b-regression"
"%FXC%" /nologo /T cs_5_0 /E main /D COMPUTESHADER /D GPUPARTICLES_PROXY_BAKE_SCENE=1 /I "features\GPUParticles\Shaders" /I "package\Shaders" /I "features\IBL\Shaders" /I "features\Skylighting\Shaders" /I "features\Volumetric Shadows\Shaders" /I "features\Exponential Height Fog\Shaders" /I "features\Light Limit Fix\Shaders" /I "features\Inverse Square Lighting\Shaders" /I "features\Dynamic Cubemaps\Shaders" /I "features\Screen-Space Shadows\Shaders" /I "features\Terrain Shadows\Shaders" /I "features\Cloud Shadows\Shaders" /Fo "build\ALL\l3b-regression\proxy_bake_scene_cs.bin" "features\GPUParticles\Shaders\GPUParticles\LightProxyBakeCS.hlsl" >> "%LOG%" 2>&1
 echo PROXY_BAKE_SCENE_CS_EXIT=%ERRORLEVEL% >> "%LOG%"
"%FXC%" /nologo /T cs_5_0 /E main /D COMPUTESHADER /D GPUPARTICLES_PROXY_BAKE_SCENE=1 /D INVERSE_SQUARE_LIGHTING=1 /I "features\GPUParticles\Shaders" /I "package\Shaders" /I "features\IBL\Shaders" /I "features\Skylighting\Shaders" /I "features\Volumetric Shadows\Shaders" /I "features\Exponential Height Fog\Shaders" /I "features\Light Limit Fix\Shaders" /I "features\Inverse Square Lighting\Shaders" /I "features\Dynamic Cubemaps\Shaders" /I "features\Screen-Space Shadows\Shaders" /I "features\Terrain Shadows\Shaders" /I "features\Cloud Shadows\Shaders" /Fo "build\ALL\l3b-regression\proxy_bake_scene_isl_cs.bin" "features\GPUParticles\Shaders\GPUParticles\LightProxyBakeCS.hlsl" >> "%LOG%" 2>&1
 echo PROXY_BAKE_SCENE_ISL_CS_EXIT=%ERRORLEVEL% >> "%LOG%"
"%FXC%" /nologo /T cs_5_0 /E main /D COMPUTESHADER /D GPUPARTICLES_PROXY_BAKE_PARTICLE=1 /I "features\GPUParticles\Shaders" /I "package\Shaders" /I "features\IBL\Shaders" /I "features\Skylighting\Shaders" /I "features\Volumetric Shadows\Shaders" /I "features\Exponential Height Fog\Shaders" /I "features\Light Limit Fix\Shaders" /I "features\Inverse Square Lighting\Shaders" /I "features\Dynamic Cubemaps\Shaders" /I "features\Screen-Space Shadows\Shaders" /I "features\Terrain Shadows\Shaders" /I "features\Cloud Shadows\Shaders" /Fo "build\ALL\l3b-regression\proxy_bake_particle_cs.bin" "features\GPUParticles\Shaders\GPUParticles\LightProxyBakeCS.hlsl" >> "%LOG%" 2>&1
 echo PROXY_BAKE_PARTICLE_CS_EXIT=%ERRORLEVEL% >> "%LOG%"
"%FXC%" /nologo /T cs_5_0 /E main /D COMPUTESHADER /D GPUPARTICLES_PROXY_BAKE_PARTICLE=1 /D INVERSE_SQUARE_LIGHTING=1 /I "features\GPUParticles\Shaders" /I "package\Shaders" /I "features\IBL\Shaders" /I "features\Skylighting\Shaders" /I "features\Volumetric Shadows\Shaders" /I "features\Exponential Height Fog\Shaders" /I "features\Light Limit Fix\Shaders" /I "features\Inverse Square Lighting\Shaders" /I "features\Dynamic Cubemaps\Shaders" /I "features\Screen-Space Shadows\Shaders" /I "features\Terrain Shadows\Shaders" /I "features\Cloud Shadows\Shaders" /Fo "build\ALL\l3b-regression\proxy_bake_particle_isl_cs.bin" "features\GPUParticles\Shaders\GPUParticles\LightProxyBakeCS.hlsl" >> "%LOG%" 2>&1
 echo PROXY_BAKE_PARTICLE_ISL_CS_EXIT=%ERRORLEVEL% >> "%LOG%"
"%FXC%" /nologo /T cs_5_0 /E main /D COMPUTESHADER /D GPUPARTICLES_PROXY_BAKE_LOCAL_ATLAS=1 /I "features\GPUParticles\Shaders" /I "package\Shaders" /I "features\IBL\Shaders" /I "features\Skylighting\Shaders" /I "features\Volumetric Shadows\Shaders" /I "features\Exponential Height Fog\Shaders" /I "features\Light Limit Fix\Shaders" /I "features\Inverse Square Lighting\Shaders" /I "features\Dynamic Cubemaps\Shaders" /I "features\Screen-Space Shadows\Shaders" /I "features\Terrain Shadows\Shaders" /I "features\Cloud Shadows\Shaders" /Fo "build\ALL\l3b-regression\proxy_bake_local_atlas_cs.bin" "features\GPUParticles\Shaders\GPUParticles\LightProxyBakeCS.hlsl" >> "%LOG%" 2>&1
 echo PROXY_BAKE_LOCAL_ATLAS_CS_EXIT=%ERRORLEVEL% >> "%LOG%"
"%FXC%" /nologo /T cs_5_0 /E main /D COMPUTESHADER /D GPUPARTICLES_PROXY_BAKE_LOCAL_ATLAS=1 /D INVERSE_SQUARE_LIGHTING=1 /I "features\GPUParticles\Shaders" /I "package\Shaders" /I "features\IBL\Shaders" /I "features\Skylighting\Shaders" /I "features\Volumetric Shadows\Shaders" /I "features\Exponential Height Fog\Shaders" /I "features\Light Limit Fix\Shaders" /I "features\Inverse Square Lighting\Shaders" /I "features\Dynamic Cubemaps\Shaders" /I "features\Screen-Space Shadows\Shaders" /I "features\Terrain Shadows\Shaders" /I "features\Cloud Shadows\Shaders" /Fo "build\ALL\l3b-regression\proxy_bake_local_atlas_isl_cs.bin" "features\GPUParticles\Shaders\GPUParticles\LightProxyBakeCS.hlsl" >> "%LOG%" 2>&1
 echo PROXY_BAKE_LOCAL_ATLAS_ISL_CS_EXIT=%ERRORLEVEL% >> "%LOG%"

rem Static volume stages: all 16 combinations of the four lighting defines.
"%FXC%" /nologo /T vs_5_0 /E main /I "features\GPUParticles\Shaders" /I "package\Shaders" /I "features\IBL\Shaders" /I "features\Skylighting\Shaders" /I "features\Volumetric Shadows\Shaders" /I "features\Exponential Height Fog\Shaders" /I "features\Light Limit Fix\Shaders" /I "features\Inverse Square Lighting\Shaders" /I "features\Dynamic Cubemaps\Shaders" /I "features\Screen-Space Shadows\Shaders" /I "features\Terrain Shadows\Shaders" /I "features\Cloud Shadows\Shaders" /Fo "build\ALL\l3a-regression\gp_volume_vs.bin" "features\GPUParticles\Shaders\GPUParticles\VolumeVS.hlsl" >> "%LOG%" 2>&1
echo VOLUME_VS_EXIT=%ERRORLEVEL% >> "%LOG%"
"%FXC%" /nologo /T vs_5_0 /E main /I "features\GPUParticles\Shaders" /I "package\Shaders" /I "features\IBL\Shaders" /I "features\Skylighting\Shaders" /I "features\Volumetric Shadows\Shaders" /I "features\Exponential Height Fog\Shaders" /I "features\Light Limit Fix\Shaders" /I "features\Inverse Square Lighting\Shaders" /I "features\Dynamic Cubemaps\Shaders" /I "features\Screen-Space Shadows\Shaders" /I "features\Terrain Shadows\Shaders" /I "features\Cloud Shadows\Shaders" /Fo "build\ALL\l3a-regression\gp_volume_box_vs.bin" "features\GPUParticles\Shaders\GPUParticles\VolumeBoxVS.hlsl" >> "%LOG%" 2>&1
echo VOLUME_BOX_VS_EXIT=%ERRORLEVEL% >> "%LOG%"
for %%A in (0 1) do for %%B in (0 1) do for %%C in (0 1) do for %%D in (0 1) do call :CHECK_VOLUME_PS %%A%%B%%C%%D %%A %%B %%C %%D
"%FXC%" /nologo /T ps_5_0 /E main /D PSHADER /D IBL /D SKYLIGHTING /D SSGI /D VOLUMETRIC_SHADOWS /D LIGHT_LIMIT_FIX=1 /D ISL=1 /D GPUPARTICLES_SCENE_VOLUMETRIC_FOG=1 /D GPUPARTICLES_TRANSPARENT_MOTION=1 /I "features\GPUParticles\Shaders" /I "package\Shaders" /I "features\IBL\Shaders" /I "features\Skylighting\Shaders" /I "features\Volumetric Shadows\Shaders" /I "features\Exponential Height Fog\Shaders" /I "features\Light Limit Fix\Shaders" /I "features\Inverse Square Lighting\Shaders" /I "features\Dynamic Cubemaps\Shaders" /I "features\Screen-Space Shadows\Shaders" /I "features\Terrain Shadows\Shaders" /I "features\Cloud Shadows\Shaders" /Fo "build\ALL\l3a-regression\gp_volume_ps_v1_full.bin" "features\GPUParticles\Shaders\GPUParticles\VolumePS.hlsl" >> "%LOG%" 2>&1
echo VOLUME_PS_V1_FULL_EXIT=%ERRORLEVEL% >> "%LOG%"
"%FXC%" /nologo /T cs_5_0 /E main /D COMPUTESHADER /D GPUPARTICLES_SCENE_VOLUMETRIC_FOG=1 /I "features\GPUParticles\Shaders" /I "package\Shaders" /I "features\IBL\Shaders" /I "features\Skylighting\Shaders" /I "features\Volumetric Shadows\Shaders" /I "features\Exponential Height Fog\Shaders" /I "features\Light Limit Fix\Shaders" /I "features\Inverse Square Lighting\Shaders" /I "features\Dynamic Cubemaps\Shaders" /I "features\Screen-Space Shadows\Shaders" /I "features\Terrain Shadows\Shaders" /I "features\Cloud Shadows\Shaders" /Fo "build\ALL\l3a-regression\gp_volume_froxel_inject_cs.bin" "features\GPUParticles\Shaders\GPUParticles\VolumeFroxelInjectCS.hlsl" >> "%LOG%" 2>&1
echo VOLUME_FROXEL_INJECT_CS_EXIT=%ERRORLEVEL% >> "%LOG%"
"%FXC%" /nologo /T cs_5_0 /E main /D COMPUTESHADER /I "features\GPUParticles\Shaders" /I "package\Shaders" /I "features\IBL\Shaders" /I "features\Skylighting\Shaders" /I "features\Volumetric Shadows\Shaders" /I "features\Exponential Height Fog\Shaders" /I "features\Light Limit Fix\Shaders" /I "features\Inverse Square Lighting\Shaders" /I "features\Dynamic Cubemaps\Shaders" /I "features\Screen-Space Shadows\Shaders" /I "features\Terrain Shadows\Shaders" /I "features\Cloud Shadows\Shaders" /Fo "build\ALL\l3a-regression\gp_volume_froxel_light_base_cs.bin" "features\GPUParticles\Shaders\GPUParticles\VolumeFroxelLightCS.hlsl" >> "%LOG%" 2>&1
echo VOLUME_FROXEL_LIGHT_BASE_CS_EXIT=%ERRORLEVEL% >> "%LOG%"
"%FXC%" /nologo /T cs_5_0 /E main /D COMPUTESHADER /D IBL /D SKYLIGHTING /D SSGI /D VOLUMETRIC_SHADOWS /D LIGHT_LIMIT_FIX=1 /D ISL=1 /I "features\GPUParticles\Shaders" /I "package\Shaders" /I "features\IBL\Shaders" /I "features\Skylighting\Shaders" /I "features\Volumetric Shadows\Shaders" /I "features\Exponential Height Fog\Shaders" /I "features\Light Limit Fix\Shaders" /I "features\Inverse Square Lighting\Shaders" /I "features\Dynamic Cubemaps\Shaders" /I "features\Screen-Space Shadows\Shaders" /I "features\Terrain Shadows\Shaders" /I "features\Cloud Shadows\Shaders" /Fo "build\ALL\l3a-regression\gp_volume_froxel_light_full_cs.bin" "features\GPUParticles\Shaders\GPUParticles\VolumeFroxelLightCS.hlsl" >> "%LOG%" 2>&1
echo VOLUME_FROXEL_LIGHT_FULL_CS_EXIT=%ERRORLEVEL% >> "%LOG%"
"%FXC%" /nologo /T cs_5_0 /E main /D COMPUTESHADER /I "features\GPUParticles\Shaders" /I "package\Shaders" /I "features\IBL\Shaders" /I "features\Skylighting\Shaders" /I "features\Volumetric Shadows\Shaders" /I "features\Exponential Height Fog\Shaders" /I "features\Light Limit Fix\Shaders" /I "features\Inverse Square Lighting\Shaders" /I "features\Dynamic Cubemaps\Shaders" /I "features\Screen-Space Shadows\Shaders" /I "features\Terrain Shadows\Shaders" /I "features\Cloud Shadows\Shaders" /Fo "build\ALL\l3a-regression\gp_volume_froxel_integrate_cs.bin" "features\GPUParticles\Shaders\GPUParticles\VolumeFroxelIntegrateCS.hlsl" >> "%LOG%" 2>&1
echo VOLUME_FROXEL_INTEGRATE_CS_EXIT=%ERRORLEVEL% >> "%LOG%"
"%FXC%" /nologo /T ps_5_0 /E main /D PSHADER /I "features\GPUParticles\Shaders" /I "package\Shaders" /I "features\IBL\Shaders" /I "features\Skylighting\Shaders" /I "features\Volumetric Shadows\Shaders" /I "features\Exponential Height Fog\Shaders" /I "features\Light Limit Fix\Shaders" /I "features\Inverse Square Lighting\Shaders" /I "features\Dynamic Cubemaps\Shaders" /I "features\Screen-Space Shadows\Shaders" /I "features\Terrain Shadows\Shaders" /I "features\Cloud Shadows\Shaders" /Fo "build\ALL\l3a-regression\gp_volume_froxel_apply_ps.bin" "features\GPUParticles\Shaders\GPUParticles\VolumeFroxelApplyPS.hlsl" >> "%LOG%" 2>&1
echo VOLUME_FROXEL_APPLY_PS_EXIT=%ERRORLEVEL% >> "%LOG%"
"%FXC%" /nologo /T ps_5_0 /E main /D PSHADER /D GPUPARTICLES_TRANSPARENT_MOTION=1 /I "features\GPUParticles\Shaders" /I "package\Shaders" /I "features\IBL\Shaders" /I "features\Skylighting\Shaders" /I "features\Volumetric Shadows\Shaders" /I "features\Exponential Height Fog\Shaders" /I "features\Light Limit Fix\Shaders" /I "features\Inverse Square Lighting\Shaders" /I "features\Dynamic Cubemaps\Shaders" /I "features\Screen-Space Shadows\Shaders" /I "features\Terrain Shadows\Shaders" /I "features\Cloud Shadows\Shaders" /Fo "build\ALL\l3a-regression\gp_volume_froxel_apply_motion_ps.bin" "features\GPUParticles\Shaders\GPUParticles\VolumeFroxelApplyPS.hlsl" >> "%LOG%" 2>&1
echo VOLUME_FROXEL_APPLY_MOTION_PS_EXIT=%ERRORLEVEL% >> "%LOG%"
"%FXC%" /nologo /T cs_5_0 /E main /D COMPUTESHADER /D GPUPARTICLES_SCENE_VOLUMETRIC_FOG=1 /D GPUPARTICLES_TRANSPARENT_MOTION=1 /I "features\GPUParticles\Shaders" /I "package\Shaders" /I "features\IBL\Shaders" /I "features\Skylighting\Shaders" /I "features\Volumetric Shadows\Shaders" /I "features\Exponential Height Fog\Shaders" /I "features\Light Limit Fix\Shaders" /I "features\Inverse Square Lighting\Shaders" /I "features\Dynamic Cubemaps\Shaders" /I "features\Screen-Space Shadows\Shaders" /I "features\Terrain Shadows\Shaders" /I "features\Cloud Shadows\Shaders" /Fo "build\ALL\l3a-regression\gp_volume_froxel_inject_motion_cs.bin" "features\GPUParticles\Shaders\GPUParticles\VolumeFroxelInjectCS.hlsl" >> "%LOG%" 2>&1
echo VOLUME_FROXEL_INJECT_MOTION_CS_EXIT=%ERRORLEVEL% >> "%LOG%"
"%FXC%" /nologo /T cs_5_0 /E main /D COMPUTESHADER /D GPUPARTICLES_TRANSPARENT_MOTION=1 /I "features\GPUParticles\Shaders" /I "package\Shaders" /I "features\IBL\Shaders" /I "features\Skylighting\Shaders" /I "features\Volumetric Shadows\Shaders" /I "features\Exponential Height Fog\Shaders" /I "features\Light Limit Fix\Shaders" /I "features\Inverse Square Lighting\Shaders" /I "features\Dynamic Cubemaps\Shaders" /I "features\Screen-Space Shadows\Shaders" /I "features\Terrain Shadows\Shaders" /I "features\Cloud Shadows\Shaders" /Fo "build\ALL\l3a-regression\gp_volume_froxel_integrate_motion_cs.bin" "features\GPUParticles\Shaders\GPUParticles\VolumeFroxelIntegrateCS.hlsl" >> "%LOG%" 2>&1
echo VOLUME_FROXEL_INTEGRATE_MOTION_CS_EXIT=%ERRORLEVEL% >> "%LOG%"
"%FXC%" /nologo /T ps_5_0 /E main /D PSHADER /I "features\GPUParticles\Shaders" /I "package\Shaders" /Fo "build\ALL\l3a-regression\gp_volume_motion_debug_ps.bin" "features\GPUParticles\Shaders\GPUParticles\MotionVectorDebugPS.hlsl" >> "%LOG%" 2>&1
echo VOLUME_MOTION_DEBUG_PS_EXIT=%ERRORLEVEL% >> "%LOG%"
"%FXC%" /nologo /T cs_5_0 /E GatherParticleScreenSpaceBounce /D COMPUTESHADER /D GI=1 /D GPUPARTICLES_BOUNCE_FROXEL=1 /D HALF_RES=1 /I "features\GPUParticles\Shaders" /I "package\Shaders" /I "features\Screen Space GI\Shaders" /Fo "build\ALL\l3a-regression\gp_volume_froxel_bounce_cs.bin" "features\GPUParticles\Shaders\GPUParticles\ParticleScreenSpaceBounceCS.hlsl" >> "%LOG%" 2>&1
echo VOLUME_FROXEL_BOUNCE_CS_EXIT=%ERRORLEVEL% >> "%LOG%"

rem L4 production prototype: the shared runtime compiler now admits GS as well.
"%FXC%" /nologo /O3 /T vs_5_0 /E main /D VSHADER /I "features\GPUParticles\Shaders" /I "package\Shaders" /I "features\IBL\Shaders" /I "features\Skylighting\Shaders" /I "features\Volumetric Shadows\Shaders" /I "features\Exponential Height Fog\Shaders" /I "features\Light Limit Fix\Shaders" /I "features\Inverse Square Lighting\Shaders" /I "features\Dynamic Cubemaps\Shaders" /I "features\Screen-Space Shadows\Shaders" /I "features\Terrain Shadows\Shaders" /I "features\Cloud Shadows\Shaders" /Fo "build\ALL\l3a-regression\gp_transmittance_delta_vs.bin" "features\GPUParticles\Shaders\GPUParticles\TransmittanceDeltaVS.hlsl" >> "%LOG%" 2>&1
echo TRANSMITTANCE_DELTA_VS_EXIT=%ERRORLEVEL% >> "%LOG%"
"%FXC%" /nologo /O3 /T gs_5_0 /E main /D GEOMETRYSHADER /I "features\GPUParticles\Shaders" /I "package\Shaders" /I "features\IBL\Shaders" /I "features\Skylighting\Shaders" /I "features\Volumetric Shadows\Shaders" /I "features\Exponential Height Fog\Shaders" /I "features\Light Limit Fix\Shaders" /I "features\Inverse Square Lighting\Shaders" /I "features\Dynamic Cubemaps\Shaders" /I "features\Screen-Space Shadows\Shaders" /I "features\Terrain Shadows\Shaders" /I "features\Cloud Shadows\Shaders" /Fo "build\ALL\l3a-regression\gp_transmittance_delta_gs.bin" "features\GPUParticles\Shaders\GPUParticles\TransmittanceDeltaGS.hlsl" >> "%LOG%" 2>&1
echo TRANSMITTANCE_DELTA_GS_EXIT=%ERRORLEVEL% >> "%LOG%"
"%FXC%" /nologo /O3 /T ps_5_0 /E main /D PSHADER /I "features\GPUParticles\Shaders" /I "package\Shaders" /I "features\IBL\Shaders" /I "features\Skylighting\Shaders" /I "features\Volumetric Shadows\Shaders" /I "features\Exponential Height Fog\Shaders" /I "features\Light Limit Fix\Shaders" /I "features\Inverse Square Lighting\Shaders" /I "features\Dynamic Cubemaps\Shaders" /I "features\Screen-Space Shadows\Shaders" /I "features\Terrain Shadows\Shaders" /I "features\Cloud Shadows\Shaders" /Fo "build\ALL\l3a-regression\gp_transmittance_delta_ps.bin" "features\GPUParticles\Shaders\GPUParticles\TransmittanceDeltaPS.hlsl" >> "%LOG%" 2>&1
echo TRANSMITTANCE_DELTA_PS_EXIT=%ERRORLEVEL% >> "%LOG%"
"%FXC%" /nologo /O3 /T cs_5_0 /E main /D COMPUTESHADER /I "features\GPUParticles\Shaders" /I "package\Shaders" /I "features\IBL\Shaders" /I "features\Skylighting\Shaders" /I "features\Volumetric Shadows\Shaders" /I "features\Exponential Height Fog\Shaders" /I "features\Light Limit Fix\Shaders" /I "features\Inverse Square Lighting\Shaders" /I "features\Dynamic Cubemaps\Shaders" /I "features\Screen-Space Shadows\Shaders" /I "features\Terrain Shadows\Shaders" /I "features\Cloud Shadows\Shaders" /Fo "build\ALL\l3a-regression\gp_transmittance_prefix_cs.bin" "features\GPUParticles\Shaders\GPUParticles\TransmittancePrefixCS.hlsl" >> "%LOG%" 2>&1
echo TRANSMITTANCE_PREFIX_CS_EXIT=%ERRORLEVEL% >> "%LOG%"
rem L4 shared surface caster: four geometry adapters, one projection/material pair.
"%FXC%" /nologo /O3 /Ges /T vs_5_0 /E main /D WINPC /D DX11 /D VSHADER /I "features\GPUParticles\Shaders" /I "package\Shaders" /Fo "build\ALL\l3a-regression\gp_l4_surface_billboard.bin" "features\GPUParticles\Shaders\GPUParticles\TransmittanceSurfaceVS.hlsl" >> "%LOG%" 2>&1
echo TRANSMITTANCE_SURFACE_VS_BILLBOARD_EXIT=%ERRORLEVEL% >> "%LOG%"
"%FXC%" /nologo /O3 /Ges /T vs_5_0 /E main /D WINPC /D DX11 /D VSHADER /D GPUPARTICLES_CROSS_BILLBOARD=1 /I "features\GPUParticles\Shaders" /I "package\Shaders" /Fo "build\ALL\l3a-regression\gp_l4_surface_cross.bin" "features\GPUParticles\Shaders\GPUParticles\TransmittanceSurfaceVS.hlsl" >> "%LOG%" 2>&1
echo TRANSMITTANCE_SURFACE_VS_CROSS_EXIT=%ERRORLEVEL% >> "%LOG%"
"%FXC%" /nologo /O3 /Ges /T vs_5_0 /E main /D WINPC /D DX11 /D VSHADER /D GPUPARTICLES_RIBBON_RENDER=1 /I "features\GPUParticles\Shaders" /I "package\Shaders" /Fo "build\ALL\l3a-regression\gp_l4_surface_ribbon.bin" "features\GPUParticles\Shaders\GPUParticles\TransmittanceSurfaceVS.hlsl" >> "%LOG%" 2>&1
echo TRANSMITTANCE_SURFACE_VS_RIBBON_EXIT=%ERRORLEVEL% >> "%LOG%"
"%FXC%" /nologo /O3 /Ges /T vs_5_0 /E main /D WINPC /D DX11 /D VSHADER /D GPUPARTICLES_L4_MESH=1 /I "features\GPUParticles\Shaders" /I "package\Shaders" /Fo "build\ALL\l3a-regression\gp_l4_surface_mesh.bin" "features\GPUParticles\Shaders\GPUParticles\TransmittanceSurfaceVS.hlsl" >> "%LOG%" 2>&1
echo TRANSMITTANCE_SURFACE_VS_MESH_EXIT=%ERRORLEVEL% >> "%LOG%"
"%FXC%" /nologo /O3 /Ges /T gs_5_0 /E main /D WINPC /D DX11 /D GEOMETRYSHADER /I "features\GPUParticles\Shaders" /I "package\Shaders" /Fo "build\ALL\l3a-regression\gp_l4_surface_gs.bin" "features\GPUParticles\Shaders\GPUParticles\TransmittanceSurfaceGS.hlsl" >> "%LOG%" 2>&1
echo TRANSMITTANCE_SURFACE_GS_EXIT=%ERRORLEVEL% >> "%LOG%"
"%FXC%" /nologo /O3 /Ges /T ps_5_0 /E main /D WINPC /D DX11 /D PSHADER /I "features\GPUParticles\Shaders" /I "package\Shaders" /Fo "build\ALL\l3a-regression\gp_l4_surface_ps.bin" "features\GPUParticles\Shaders\GPUParticles\TransmittanceSurfacePS.hlsl" >> "%LOG%" 2>&1
echo TRANSMITTANCE_SURFACE_PS_EXIT=%ERRORLEVEL% >> "%LOG%"
rem Temporary capture is a define variant, not a new stage/version.
"%FXC%" /nologo /O3 /T cs_5_0 /E main /D COMPUTESHADER /D GPUPARTICLES_TRANSMITTANCE_CAPTURE=1 /I "features\GPUParticles\Shaders" /I "package\Shaders" /I "features\IBL\Shaders" /I "features\Skylighting\Shaders" /I "features\Volumetric Shadows\Shaders" /I "features\Exponential Height Fog\Shaders" /I "features\Light Limit Fix\Shaders" /I "features\Inverse Square Lighting\Shaders" /I "features\Dynamic Cubemaps\Shaders" /I "features\Screen-Space Shadows\Shaders" /I "features\Terrain Shadows\Shaders" /I "features\Cloud Shadows\Shaders" /Fo "build\ALL\l3a-regression\gp_transmittance_capture_cs.bin" "features\GPUParticles\Shaders\GPUParticles\TransmittancePrefixCS.hlsl" >> "%LOG%" 2>&1
echo TRANSMITTANCE_CAPTURE_CS_EXIT=%ERRORLEVEL% >> "%LOG%"
"%FXC%" /nologo /O3 /T cs_5_0 /E main /D COMPUTESHADER /D GPUPARTICLES_TRANSMITTANCE_CAPTURE=1 /D GPUPARTICLES_TRANSMITTANCE_CAPTURE_DENSITY=1 /I "features\GPUParticles\Shaders" /I "package\Shaders" /I "features\IBL\Shaders" /I "features\Skylighting\Shaders" /I "features\Volumetric Shadows\Shaders" /I "features\Exponential Height Fog\Shaders" /I "features\Light Limit Fix\Shaders" /I "features\Inverse Square Lighting\Shaders" /I "features\Dynamic Cubemaps\Shaders" /I "features\Screen-Space Shadows\Shaders" /I "features\Terrain Shadows\Shaders" /I "features\Cloud Shadows\Shaders" /Fo "build\ALL\l3a-regression\gp_capture_density.bin" "features\GPUParticles\Shaders\GPUParticles\TransmittancePrefixCS.hlsl" >> "%LOG%" 2>&1
echo TRANSMITTANCE_CAPTURE_DENSITY_CS_EXIT=%ERRORLEVEL% >> "%LOG%"
"%FXC%" /nologo /O3 /T cs_5_0 /E main /D COMPUTESHADER /D GPUPARTICLES_TRANSMITTANCE_CAPTURE=1 /D GPUPARTICLES_TRANSMITTANCE_CAPTURE_PIXEL=1 /I "features\GPUParticles\Shaders" /I "package\Shaders" /I "features\IBL\Shaders" /I "features\Skylighting\Shaders" /I "features\Volumetric Shadows\Shaders" /I "features\Exponential Height Fog\Shaders" /I "features\Light Limit Fix\Shaders" /I "features\Inverse Square Lighting\Shaders" /I "features\Dynamic Cubemaps\Shaders" /I "features\Screen-Space Shadows\Shaders" /I "features\Terrain Shadows\Shaders" /I "features\Cloud Shadows\Shaders" /Fo "build\ALL\l3a-regression\gp_capture_pixel.bin" "features\GPUParticles\Shaders\GPUParticles\TransmittancePrefixCS.hlsl" >> "%LOG%" 2>&1
echo TRANSMITTANCE_CAPTURE_PIXEL_CS_EXIT=%ERRORLEVEL% >> "%LOG%"
"%FXC%" /nologo /O3 /T ps_5_0 /E main /D PSHADER /D GPUPARTICLES_TRANSMITTANCE_CALIBRATION=1 /I "features\GPUParticles\Shaders" /I "package\Shaders" /I "features\IBL\Shaders" /I "features\Skylighting\Shaders" /I "features\Volumetric Shadows\Shaders" /I "features\Exponential Height Fog\Shaders" /I "features\Light Limit Fix\Shaders" /I "features\Inverse Square Lighting\Shaders" /I "features\Dynamic Cubemaps\Shaders" /I "features\Screen-Space Shadows\Shaders" /I "features\Terrain Shadows\Shaders" /I "features\Cloud Shadows\Shaders" /Fo "build\ALL\l3a-regression\gp_capture_calibration.bin" "features\GPUParticles\Shaders\GPUParticles\TransmittanceDiagnosticPS.hlsl" >> "%LOG%" 2>&1
echo TRANSMITTANCE_CALIBRATION_PS_EXIT=%ERRORLEVEL% >> "%LOG%"
"%FXC%" /nologo /O3 /T ps_5_0 /E main /D PSHADER /D GPUPARTICLES_TRANSMITTANCE_REPLAY=1 /I "features\GPUParticles\Shaders" /I "package\Shaders" /I "features\IBL\Shaders" /I "features\Skylighting\Shaders" /I "features\Volumetric Shadows\Shaders" /I "features\Exponential Height Fog\Shaders" /I "features\Light Limit Fix\Shaders" /I "features\Inverse Square Lighting\Shaders" /I "features\Dynamic Cubemaps\Shaders" /I "features\Screen-Space Shadows\Shaders" /I "features\Terrain Shadows\Shaders" /I "features\Cloud Shadows\Shaders" /Fo "build\ALL\l3a-regression\gp_replay_ps.bin" "features\GPUParticles\Shaders\GPUParticles\TransmittanceDeltaPS.hlsl" >> "%LOG%" 2>&1
echo TRANSMITTANCE_REPLAY_PS_EXIT=%ERRORLEVEL% >> "%LOG%"
"%FXC%" /nologo /O3 /T cs_5_0 /E main /D COMPUTESHADER /D GPUPARTICLES_TRANSMITTANCE_CAPTURE=1 /D GPUPARTICLES_TRANSMITTANCE_CAPTURE_REPLAY=1 /I "features\GPUParticles\Shaders" /I "package\Shaders" /I "features\IBL\Shaders" /I "features\Skylighting\Shaders" /I "features\Volumetric Shadows\Shaders" /I "features\Exponential Height Fog\Shaders" /I "features\Light Limit Fix\Shaders" /I "features\Inverse Square Lighting\Shaders" /I "features\Dynamic Cubemaps\Shaders" /I "features\Screen-Space Shadows\Shaders" /I "features\Terrain Shadows\Shaders" /I "features\Cloud Shadows\Shaders" /Fo "build\ALL\l3a-regression\gp_replay_reduction.bin" "features\GPUParticles\Shaders\GPUParticles\TransmittancePrefixCS.hlsl" >> "%LOG%" 2>&1
echo TRANSMITTANCE_REPLAY_REDUCTION_CS_EXIT=%ERRORLEVEL% >> "%LOG%"

rem L4 session-only diagnostic PS; reuses the existing VolumeVS.
"%FXC%" /nologo /O3 /T ps_5_0 /E main /D PSHADER /I "features\GPUParticles\Shaders" /I "package\Shaders" /I "features\IBL\Shaders" /I "features\Skylighting\Shaders" /I "features\Volumetric Shadows\Shaders" /I "features\Exponential Height Fog\Shaders" /I "features\Light Limit Fix\Shaders" /I "features\Inverse Square Lighting\Shaders" /I "features\Dynamic Cubemaps\Shaders" /I "features\Screen-Space Shadows\Shaders" /I "features\Terrain Shadows\Shaders" /I "features\Cloud Shadows\Shaders" /Fo "build\ALL\l3a-regression\gp_transmittance_diagnostic_ps.bin" "features\GPUParticles\Shaders\GPUParticles\TransmittanceDiagnosticPS.hlsl" >> "%LOG%" 2>&1
echo TRANSMITTANCE_DIAGNOSTIC_PS_EXIT=%ERRORLEVEL% >> "%LOG%"

rem Ribbon opt-in stages and every reachable rendering/light feature combination.
call :CHECK_RIBBON_CS RibbonChainCS "" CHAIN
call :CHECK_RIBBON_CS RibbonPrepareCS "" PREPARE
call :CHECK_RIBBON_CS RibbonSegmentsCS "" SEGMENTS
call :CHECK_RIBBON_CS RibbonSortBuildCS "" SORT_BUILD
call :CHECK_RIBBON_CS RibbonChainCS "/D GPUPARTICLES_RIBBON_RESET=1" CHAIN_RESET
call :CHECK_RIBBON_CS EmitCS "/D GPUPARTICLES_RIBBON_CHAIN=1" EMIT_CHAIN
call :CHECK_RIBBON_VS ADDITIVE ""
call :CHECK_RIBBON_VS SORTED "/D GPUPARTICLES_SORTED_LIST=1"
call :CHECK_RIBBON_VS CROSS "/D GPUPARTICLES_SORTED_LIST=1 /D GPUPARTICLES_CROSS_BILLBOARD=1"
for %%I in (0 1) do for %%S in (0 1) do for %%G in (0 1) do for %%V in (0 1) do for %%D in (0 1) do call :CHECK_RIBBON_PS %%I %%S %%G %%V %%D

rem Mesh compute variants and post-sort variable-triangle bridge.
call :CHECK_MESH_CS EmitCS "/D GPUPARTICLES_MESH=1" EMIT
call :CHECK_MESH_CS SimulateCS "/D GPUPARTICLES_MESH=1" SIMULATE
for %%M in (Count Scan Add Expand Args) do call :CHECK_MESH_CS MeshTriangle%%MCS "" TRIANGLE_%%M
rem Cross/Ribbon are not forced on: compile each actual old-form combination.
for %%S in (0 1) do for %%C in (0 1) do for %%R in (0 1) do call :CHECK_MESH_VS %%S %%C %%R
rem All lighting, clip-probe and Ribbon signatures reachable by Mesh groups.
for %%I in (0 1) do for %%S in (0 1) do for %%G in (0 1) do for %%V in (0 1) do for %%D in (0 1) do for %%L in (0 1) do for %%C in (0 1) do for %%R in (0 1) do call :CHECK_MESH_PS %%I %%S %%G %%V %%D %%L %%C %%R

rem Legacy compile-only Opaque Mesh PS: retained for regression, NOT selected by C++.
for %%I in (0 1) do for %%S in (0 1) do for %%G in (0 1) do for %%V in (0 1) do for %%L in (0 1) do for %%C in (0 1) do call :CHECK_MESH_OPAQUE_PS %%I %%S %%G %%V %%L %%C

rem Native Opaque Mesh stages: GPUParticlesMeshSurfaceRuntime.h selects DIRECT VS;
rem keep the non-direct geometry reference compile-only. History off is MESH_EMIT above.
call :CHECK_MESH_DEFERRED_VS DIRECT "/D GPUPARTICLES_MESH_SURFACE_DIRECT=1"
call :CHECK_MESH_DEFERRED_VS REFERENCE ""
call :CHECK_MESH_CS MeshMotionCaptureCS "" MOTION_CAPTURE
rem Direct mesh dispatch emits and simulates use the unified Mesh state shader without history macros.
rem Native contact only publishes a bounded selected emitter; keep all four actual signatures.
call :CHECK_MESH_CS NativeContactPublishCS "" NATIVE_CONTACT_BILLBOARD
call :CHECK_MESH_CS NativeContactPublishCS "/D GPUPARTICLES_CROSS_BILLBOARD=1" NATIVE_CONTACT_CROSS
call :CHECK_MESH_CS NativeContactPublishCS "/D GPUPARTICLES_MESH=1" NATIVE_CONTACT_MESH
rem Surface::FeatureDefines bit order: LLF, IBL, sky, VSM, screen shadows, terrain, cloud, EHF, ISL.
rem Each native PS is compiled for ALL 2^9 runtime keys, not representative subsets.
rem IBL may be undefined by native Lighting without DYNAMIC_CUBEMAPS; do not invent it.
for %%L in (0 1) do for %%I in (0 1) do for %%S in (0 1) do for %%V in (0 1) do for %%H in (0 1) do for %%T in (0 1) do for %%C in (0 1) do for %%F in (0 1) do for %%Q in (0 1) do call :CHECK_MESH_DEFERRED_PS %%L %%I %%S %%V %%H %%T %%C %%F %%Q
for %%L in (0 1) do for %%I in (0 1) do for %%S in (0 1) do for %%V in (0 1) do for %%H in (0 1) do for %%T in (0 1) do for %%C in (0 1) do for %%F in (0 1) do for %%Q in (0 1) do call :CHECK_MESH_DEFERRED_DEPTH_PS %%L %%I %%S %%V %%H %%T %%C %%F %%Q
for %%L in (0 1) do for %%I in (0 1) do for %%S in (0 1) do for %%V in (0 1) do for %%H in (0 1) do for %%T in (0 1) do for %%C in (0 1) do for %%F in (0 1) do for %%Q in (0 1) do call :CHECK_MESH_DEFERRED_COVERAGE_PS %%L %%I %%S %%V %%H %%T %%C %%F %%Q
rem DepthResources compiles this file directly: exact VSHADER/PSHADER + strict/WX/O3.
"%FXC%" /nologo /O3 /Ges /WX /T vs_5_0 /E main /D VSHADER=1 /Fo "build\ALL\l3a-regression\gp_mesh_scene_depth_merge_vs.bin" "features\GPUParticles\Shaders\GPUParticles\MeshSurfaceDepthMerge.hlsl" >> "%LOG%" 2>&1
echo MESH_SCENE_DEPTH_MERGE_VS_EXIT=%ERRORLEVEL% >> "%LOG%"
"%FXC%" /nologo /O3 /Ges /WX /T ps_5_0 /E main /D PSHADER=1 /Fo "build\ALL\l3a-regression\gp_mesh_scene_depth_merge_ps.bin" "features\GPUParticles\Shaders\GPUParticles\MeshSurfaceDepthMerge.hlsl" >> "%LOG%" 2>&1
echo MESH_SCENE_DEPTH_MERGE_PS_EXIT=%ERRORLEVEL% >> "%LOG%"
rem Native sun depth caster: VS only, with the runtime stage define and no feature defines.
"%FXC%" /nologo /O3 /Ges /T vs_5_0 /E main /D VSHADER /I "features\GPUParticles\Shaders" /I "package\Shaders" /Fo "build\ALL\l3a-regression\gp_mesh_sun_shadow_vs.bin" "features\GPUParticles\Shaders\GPUParticles\MeshSunShadowVS.hlsl" >> "%LOG%" 2>&1
echo MESH_SUN_SHADOW_VS_EXIT=%ERRORLEVEL% >> "%LOG%"
"%FXC%" /nologo /O3 /Ges /T cs_5_0 /E main /D COMPUTESHADER /D GPUPARTICLES_MESH_SUN_PROBE_MODE=0 /I "features\GPUParticles\Shaders" /I "package\Shaders" /Fo "build\ALL\l3a-regression\gp_mesh_sun_shadow_probe_producer_cs.bin" "features\GPUParticles\Shaders\GPUParticles\MeshSunShadowProbeCS.hlsl" >> "%LOG%" 2>&1
echo MESH_SUN_SHADOW_PROBE_PRODUCER_CS_EXIT=%ERRORLEVEL% >> "%LOG%"
"%FXC%" /nologo /O3 /Ges /T cs_5_0 /E main /D COMPUTESHADER /D GPUPARTICLES_MESH_SUN_PROBE_MODE=1 /I "features\GPUParticles\Shaders" /I "package\Shaders" /Fo "build\ALL\l3a-regression\gp_mesh_sun_shadow_probe_consumer_cs.bin" "features\GPUParticles\Shaders\GPUParticles\MeshSunShadowProbeCS.hlsl" >> "%LOG%" 2>&1
echo MESH_SUN_SHADOW_PROBE_CONSUMER_CS_EXIT=%ERRORLEVEL% >> "%LOG%"
"%FXC%" /nologo /O3 /Ges /T cs_5_0 /E main /D COMPUTESHADER /D GPUPARTICLES_MESH_SUN_PROBE_MODE=2 /I "features\GPUParticles\Shaders" /I "package\Shaders" /Fo "build\ALL\l3a-regression\gp_mesh_sun_shadow_probe_mask_cs.bin" "features\GPUParticles\Shaders\GPUParticles\MeshSunShadowProbeCS.hlsl" >> "%LOG%" 2>&1
echo MESH_SUN_SHADOW_PROBE_MASK_CS_EXIT=%ERRORLEVEL% >> "%LOG%"

rem Shared surface consumers: native-only AND opt-in, with exact runtime define sets.
rem CompileDeferredComposite: exterior 2^5, interior 2^4 (never interior Skylighting),
rem each with DEFERRED_SURFACE_COMPOSITION off/on: 96 distinct compiler inputs.
for %%D in (0 1) do for %%S in (0 1) do for %%G in (0 1) do for %%I in (0 1) do for %%T in (0 1) do for %%C in (0 1) do call :CHECK_DEFERRED_COMPOSITE_CS 0 %%D %%S %%G %%I %%T %%C
for %%D in (0 1) do for %%G in (0 1) do for %%I in (0 1) do for %%T in (0 1) do for %%C in (0 1) do call :CHECK_DEFERRED_COMPOSITE_CS 1 %%D 0 %%G %%I %%T %%C
for %%C in (0 1) do call :CHECK_SURFACE_SSS_CS HORIZONTAL "/D HORIZONTAL" %%C
for %%C in (0 1) do call :CHECK_SURFACE_SSS_CS VERTICAL "" %%C
for %%C in (0 1) do call :CHECK_SURFACE_SSS_CS BURLEY "/D BURLEY" %%C
call :CHECK_TERRAIN_DEPTH_CS DEPTH_BLEND ""
call :CHECK_TERRAIN_DEPTH_CS FINAL_SCENE_DEPTH "/D PUBLISH_FINAL_SCENE_DEPTH=1"
rem Early Off coverage is distinct from final publication; never combine both defines.
call :CHECK_TERRAIN_DEPTH_CS MESH_OFF_PREPASS "/D PUBLISH_MESH_OFF_PREPASS=1"

rem Fixed public decal/source adapters: exact entries/macros from DeferredSurfaceDecalBridge.
call :CHECK_SURFACE_COMPOSITION_BRIDGE FullscreenVS vs_5_0 "/D VSHADER=1"
for %%P in (InitialiseAO ClearSourceAO RestoreSource NeutraliseSource) do call :CHECK_SURFACE_COMPOSITION_BRIDGE %%P ps_5_0 ""

rem Reuse the exact SSGI gather entry with the three producer resolutions and both layouts.
for %%R in (0 1) do call :CHECK_PARTICLE_BOUNCE_CS FULL "" %%R
for %%R in (0 1) do call :CHECK_PARTICLE_BOUNCE_CS HALF "/D HALF_RES=1" %%R
for %%R in (0 1) do call :CHECK_PARTICLE_BOUNCE_CS QUARTER "/D QUARTER_RES=1" %%R

rem Transparent consumers: baseline and all optional lighting inputs. The legacy
rem lighting matrix above remains intact. Motion never shares the clip UAV slots.
for %%L in (0 1) do for %%M in (0 1) do call :CHECK_PARTICLE_SCENE_PS RenderPS SPRITE %%L %%M 0 0 0
for %%L in (0 1) do for %%M in (0 1) do call :CHECK_PARTICLE_SCENE_PS RenderPS RIBBON %%L %%M 0 1 0
for %%L in (0 1) do for %%M in (0 1) do call :CHECK_PARTICLE_SCENE_PS VolumePS VOLUME %%L %%M 0 0 0
for %%L in (0 1) do for %%M in (0 1) do call :CHECK_PARTICLE_SCENE_PS MeshRenderPS MESH %%L %%M 0 0 %%L
for %%L in (0 1) do for %%M in (0 1) do call :CHECK_PARTICLE_SCENE_PS MeshRenderPS MESH_RIBBON %%L %%M 0 1 %%L
for %%L in (0 1) do call :CHECK_PARTICLE_SCENE_PS RenderPS SPRITE_CLIP %%L 0 1 0 0
for %%L in (0 1) do call :CHECK_PARTICLE_SCENE_PS RenderPS RIBBON_CLIP %%L 0 1 1 0

rem F3: GPU-only per-particle clustered light injection and LightLimitFix cluster culling.
"%FXC%" /nologo /O3 /Ges /T cs_5_0 /E main /D WINPC /D DX11 /D COMPUTESHADER /I "features\GPUParticles\Shaders" /I "features\Light Limit Fix\Shaders" /I "package\Shaders" /Fo "build\ALL\l3a-regression\gp_light_inject_cs.bin" "features\GPUParticles\Shaders\GPUParticles\LightInjectCS.hlsl" >> "%LOG%" 2>&1
echo LIGHT_INJECT_CS_EXIT=%ERRORLEVEL% >> "%LOG%"
"%FXC%" /nologo /O3 /Ges /T cs_5_0 /E main /D WINPC /D DX11 /D COMPUTESHADER /I "features\Light Limit Fix\Shaders" /I "package\Shaders" /Fo "build\ALL\l3a-regression\llf_cluster_culling_cs.bin" "features\Light Limit Fix\Shaders\LightLimitFix\ClusterCullingCS.hlsl" >> "%LOG%" 2>&1
echo LLF_CLUSTER_CULLING_CS_EXIT=%ERRORLEVEL% >> "%LOG%"

echo === DONE === >> "%LOG%"
exit /b 0

:CHECK_PARTICLE_BOUNCE_CS
set "BOUNCE_DEFINES="
if "%3" == "1" set "BOUNCE_DEFINES=/D GPUPARTICLES_BOUNCE_RIBBON=1"
"%FXC%" /nologo /O3 /Ges /T cs_5_0 /E GatherParticleScreenSpaceBounce /D WINPC /D DX11 /D COMPUTESHADER /D GI=1 %~2 %BOUNCE_DEFINES% /I "features\GPUParticles\Shaders" /I "package\Shaders" /I "features\Screen Space GI\Shaders" /Fo "build\ALL\l3a-regression\gp_particle_bounce_cs_%1_%3.bin" "features\GPUParticles\Shaders\GPUParticles\ParticleScreenSpaceBounceCS.hlsl" >> "%LOG%" 2>&1
echo PARTICLE_BOUNCE_CS_%1_%3_EXIT=%ERRORLEVEL% >> "%LOG%"
exit /b 0

:CHECK_PARTICLE_SCENE_PS
set "SCENE_DEFINES=/D GPUPARTICLES_SCENE_VOLUMETRIC_FOG=1"
if "%3" == "1" set "SCENE_DEFINES=%SCENE_DEFINES% /D IBL /D SKYLIGHTING /D SSGI /D VOLUMETRIC_SHADOWS"
if "%4" == "1" set "SCENE_DEFINES=%SCENE_DEFINES% /D GPUPARTICLES_TRANSPARENT_MOTION=1"
if "%5" == "1" set "SCENE_DEFINES=%SCENE_DEFINES% /D GPUPARTICLES_CLIP_PROBE=1"
if "%6" == "1" set "SCENE_DEFINES=%SCENE_DEFINES% /D GPUPARTICLES_RIBBON_RENDER=1"
if "%7" == "1" set "SCENE_DEFINES=%SCENE_DEFINES% /D INVERSE_SQUARE_LIGHTING=1 /D DYNAMIC_CUBEMAPS=1"
"%FXC%" /nologo /O3 /Ges /T ps_5_0 /E main /D WINPC /D DX11 /D PSHADER %SCENE_DEFINES% /I "features\GPUParticles\Shaders" /I "package\Shaders" /I "features\IBL\Shaders" /I "features\Skylighting\Shaders" /I "features\Volumetric Shadows\Shaders" /I "features\Exponential Height Fog\Shaders" /I "features\Light Limit Fix\Shaders" /I "features\Inverse Square Lighting\Shaders" /I "features\Dynamic Cubemaps\Shaders" /I "features\Screen-Space Shadows\Shaders" /I "features\Terrain Shadows\Shaders" /I "features\Cloud Shadows\Shaders" /Fo "build\ALL\l3a-regression\gp_particle_scene_%2_%3%4%5.bin" "features\GPUParticles\Shaders\GPUParticles\%1.hlsl" >> "%LOG%" 2>&1
echo PARTICLE_SCENE_PS_%2_%3%4%5_EXIT=%ERRORLEVEL% >> "%LOG%"
exit /b 0

:CHECK_VOLUME_PS
set "VOLUME_DEFINES="
if "%2" == "1" set "VOLUME_DEFINES=%VOLUME_DEFINES% /D IBL"
if "%3" == "1" set "VOLUME_DEFINES=%VOLUME_DEFINES% /D SKYLIGHTING"
if "%4" == "1" set "VOLUME_DEFINES=%VOLUME_DEFINES% /D SSGI"
if "%5" == "1" set "VOLUME_DEFINES=%VOLUME_DEFINES% /D VOLUMETRIC_SHADOWS"
"%FXC%" /nologo /T ps_5_0 /E main /D PSHADER %VOLUME_DEFINES% /I "features\GPUParticles\Shaders" /I "package\Shaders" /I "features\IBL\Shaders" /I "features\Skylighting\Shaders" /I "features\Volumetric Shadows\Shaders" /I "features\Exponential Height Fog\Shaders" /I "features\Light Limit Fix\Shaders" /I "features\Inverse Square Lighting\Shaders" /I "features\Dynamic Cubemaps\Shaders" /I "features\Screen-Space Shadows\Shaders" /I "features\Terrain Shadows\Shaders" /I "features\Cloud Shadows\Shaders" /Fo "build\ALL\l3a-regression\gp_volume_ps_%1.bin" "features\GPUParticles\Shaders\GPUParticles\VolumePS.hlsl" >> "%LOG%" 2>&1
echo VOLUME_PS_%1_EXIT=%ERRORLEVEL% >> "%LOG%"
exit /b 0

:CHECK_RIBBON_CS
"%FXC%" /nologo /O3 /Ges /T cs_5_0 /E main /D WINPC /D DX11 /D COMPUTESHADER %~2 /I "features\GPUParticles\Shaders" /I "package\Shaders" /I "features\IBL\Shaders" /I "features\Skylighting\Shaders" /I "features\Volumetric Shadows\Shaders" /I "features\Exponential Height Fog\Shaders" /I "features\Light Limit Fix\Shaders" /I "features\Inverse Square Lighting\Shaders" /I "features\Dynamic Cubemaps\Shaders" /I "features\Screen-Space Shadows\Shaders" /I "features\Terrain Shadows\Shaders" /I "features\Cloud Shadows\Shaders" /Fo "build\ALL\l3a-regression\gp_ribbon_%3.bin" "features\GPUParticles\Shaders\GPUParticles\%1.hlsl" >> "%LOG%" 2>&1
echo RIBBON_%3_EXIT=%ERRORLEVEL% >> "%LOG%"
exit /b 0

:CHECK_RIBBON_VS
"%FXC%" /nologo /O3 /Ges /T vs_5_0 /E main /D WINPC /D DX11 /D VSHADER /D GPUPARTICLES_RIBBON_RENDER=1 %~2 /I "features\GPUParticles\Shaders" /I "package\Shaders" /I "features\IBL\Shaders" /I "features\Skylighting\Shaders" /I "features\Volumetric Shadows\Shaders" /I "features\Exponential Height Fog\Shaders" /I "features\Light Limit Fix\Shaders" /I "features\Inverse Square Lighting\Shaders" /I "features\Dynamic Cubemaps\Shaders" /I "features\Screen-Space Shadows\Shaders" /I "features\Terrain Shadows\Shaders" /I "features\Cloud Shadows\Shaders" /Fo "build\ALL\l3a-regression\gp_ribbon_vs_%1.bin" "features\GPUParticles\Shaders\GPUParticles\RenderVS.hlsl" >> "%LOG%" 2>&1
echo RIBBON_VS_%1_EXIT=%ERRORLEVEL% >> "%LOG%"
exit /b 0

:CHECK_RIBBON_PS
set "RIBBON_DEFINES="
if "%1" == "1" set "RIBBON_DEFINES=%RIBBON_DEFINES% /D IBL"
if "%2" == "1" set "RIBBON_DEFINES=%RIBBON_DEFINES% /D SKYLIGHTING"
if "%3" == "1" set "RIBBON_DEFINES=%RIBBON_DEFINES% /D SSGI"
if "%4" == "1" set "RIBBON_DEFINES=%RIBBON_DEFINES% /D VOLUMETRIC_SHADOWS"
if "%5" == "1" set "RIBBON_DEFINES=%RIBBON_DEFINES% /D GPUPARTICLES_CLIP_PROBE=1"
"%FXC%" /nologo /O3 /Ges /T ps_5_0 /E main /D WINPC /D DX11 /D PSHADER /D GPUPARTICLES_RIBBON_RENDER=1 %RIBBON_DEFINES% /I "features\GPUParticles\Shaders" /I "package\Shaders" /I "features\IBL\Shaders" /I "features\Skylighting\Shaders" /I "features\Volumetric Shadows\Shaders" /I "features\Exponential Height Fog\Shaders" /I "features\Light Limit Fix\Shaders" /I "features\Inverse Square Lighting\Shaders" /I "features\Dynamic Cubemaps\Shaders" /I "features\Screen-Space Shadows\Shaders" /I "features\Terrain Shadows\Shaders" /I "features\Cloud Shadows\Shaders" /Fo "build\ALL\l3a-regression\gp_ribbon_ps_%1%2%3%4%5.bin" "features\GPUParticles\Shaders\GPUParticles\RenderPS.hlsl" >> "%LOG%" 2>&1
echo RIBBON_PS_%1%2%3%4%5_EXIT=%ERRORLEVEL% >> "%LOG%"
exit /b 0

:CHECK_MESH_CS
"%FXC%" /nologo /O3 /Ges /T cs_5_0 /E main /D WINPC /D DX11 /D COMPUTESHADER %~2 /I "features\GPUParticles\Shaders" /I "package\Shaders" /I "features\IBL\Shaders" /I "features\Skylighting\Shaders" /I "features\Volumetric Shadows\Shaders" /I "features\Exponential Height Fog\Shaders" /I "features\Light Limit Fix\Shaders" /I "features\Inverse Square Lighting\Shaders" /I "features\Dynamic Cubemaps\Shaders" /I "features\Screen-Space Shadows\Shaders" /I "features\Terrain Shadows\Shaders" /I "features\Cloud Shadows\Shaders" /Fo "build\ALL\l3a-regression\gp_mesh_%3.bin" "features\GPUParticles\Shaders\GPUParticles\%1.hlsl" >> "%LOG%" 2>&1
echo MESH_%3_CS_EXIT=%ERRORLEVEL% >> "%LOG%"
exit /b 0

:CHECK_MESH_VS
set "MESH_DEFINES="
if "%1" == "1" set "MESH_DEFINES=%MESH_DEFINES% /D GPUPARTICLES_SORTED_LIST=1"
if "%2" == "1" set "MESH_DEFINES=%MESH_DEFINES% /D GPUPARTICLES_CROSS_BILLBOARD=1"
if "%3" == "1" set "MESH_DEFINES=%MESH_DEFINES% /D GPUPARTICLES_RIBBON_RENDER=1"
"%FXC%" /nologo /O3 /Ges /T vs_5_0 /E main /D WINPC /D DX11 /D VSHADER %MESH_DEFINES% /I "features\GPUParticles\Shaders" /I "package\Shaders" /I "features\IBL\Shaders" /I "features\Skylighting\Shaders" /I "features\Volumetric Shadows\Shaders" /I "features\Exponential Height Fog\Shaders" /I "features\Light Limit Fix\Shaders" /I "features\Inverse Square Lighting\Shaders" /I "features\Dynamic Cubemaps\Shaders" /I "features\Screen-Space Shadows\Shaders" /I "features\Terrain Shadows\Shaders" /I "features\Cloud Shadows\Shaders" /Fo "build\ALL\l3a-regression\gp_mesh_vs_%1%2%3.bin" "features\GPUParticles\Shaders\GPUParticles\MeshRenderVS.hlsl" >> "%LOG%" 2>&1
echo MESH_VS_%1%2%3_EXIT=%ERRORLEVEL% >> "%LOG%"
exit /b 0

:CHECK_MESH_PS
set "MESH_DEFINES="
if "%1" == "1" set "MESH_DEFINES=%MESH_DEFINES% /D IBL"
if "%2" == "1" set "MESH_DEFINES=%MESH_DEFINES% /D SKYLIGHTING"
if "%3" == "1" set "MESH_DEFINES=%MESH_DEFINES% /D SSGI"
if "%4" == "1" set "MESH_DEFINES=%MESH_DEFINES% /D VOLUMETRIC_SHADOWS"
if "%5" == "1" set "MESH_DEFINES=%MESH_DEFINES% /D GPUPARTICLES_CLIP_PROBE=1"
if "%6" == "1" set "MESH_DEFINES=%MESH_DEFINES% /D INVERSE_SQUARE_LIGHTING=1"
if "%7" == "1" set "MESH_DEFINES=%MESH_DEFINES% /D DYNAMIC_CUBEMAPS=1"
if "%8" == "1" set "MESH_DEFINES=%MESH_DEFINES% /D GPUPARTICLES_RIBBON_RENDER=1"
"%FXC%" /nologo /O3 /Ges /T ps_5_0 /E main /D WINPC /D DX11 /D PSHADER %MESH_DEFINES% /I "features\GPUParticles\Shaders" /I "package\Shaders" /I "features\IBL\Shaders" /I "features\Skylighting\Shaders" /I "features\Volumetric Shadows\Shaders" /I "features\Exponential Height Fog\Shaders" /I "features\Light Limit Fix\Shaders" /I "features\Inverse Square Lighting\Shaders" /I "features\Dynamic Cubemaps\Shaders" /I "features\Screen-Space Shadows\Shaders" /I "features\Terrain Shadows\Shaders" /I "features\Cloud Shadows\Shaders" /Fo "build\ALL\l3a-regression\gp_mesh_ps_%1%2%3%4%5%6%7%8.bin" "features\GPUParticles\Shaders\GPUParticles\MeshRenderPS.hlsl" >> "%LOG%" 2>&1
echo MESH_PS_%1%2%3%4%5%6%7%8_EXIT=%ERRORLEVEL% >> "%LOG%"
exit /b 0

:CHECK_MESH_OPAQUE_PS
set "MESH_OPAQUE_DEFINES="
if "%1" == "1" set "MESH_OPAQUE_DEFINES=%MESH_OPAQUE_DEFINES% /D IBL"
if "%2" == "1" set "MESH_OPAQUE_DEFINES=%MESH_OPAQUE_DEFINES% /D SKYLIGHTING"
if "%3" == "1" set "MESH_OPAQUE_DEFINES=%MESH_OPAQUE_DEFINES% /D SSGI"
if "%4" == "1" set "MESH_OPAQUE_DEFINES=%MESH_OPAQUE_DEFINES% /D VOLUMETRIC_SHADOWS"
if "%5" == "1" set "MESH_OPAQUE_DEFINES=%MESH_OPAQUE_DEFINES% /D INVERSE_SQUARE_LIGHTING=1"
if "%6" == "1" set "MESH_OPAQUE_DEFINES=%MESH_OPAQUE_DEFINES% /D DYNAMIC_CUBEMAPS=1"
"%FXC%" /nologo /O3 /Ges /T ps_5_0 /E main /D WINPC /D DX11 /D PSHADER %MESH_OPAQUE_DEFINES% /I "features\GPUParticles\Shaders" /I "package\Shaders" /I "features\IBL\Shaders" /I "features\Skylighting\Shaders" /I "features\Volumetric Shadows\Shaders" /I "features\Exponential Height Fog\Shaders" /I "features\Light Limit Fix\Shaders" /I "features\Inverse Square Lighting\Shaders" /I "features\Dynamic Cubemaps\Shaders" /I "features\Screen-Space Shadows\Shaders" /I "features\Terrain Shadows\Shaders" /I "features\Cloud Shadows\Shaders" /Fo "build\ALL\l3a-regression\gp_mesh_opaque_ps_%1%2%3%4%5%6.bin" "features\GPUParticles\Shaders\GPUParticles\MeshOpaquePS.hlsl" >> "%LOG%" 2>&1
echo MESH_OPAQUE_PS_%1%2%3%4%5%6_EXIT=%ERRORLEVEL% >> "%LOG%"
exit /b 0

:CHECK_MESH_DEFERRED_VS
"%FXC%" /nologo /O3 /Ges /T vs_5_0 /E main /D WINPC /D DX11 /D VSHADER /D GPUPARTICLES_MESH_SURFACE=1 %~2 /I "features\GPUParticles\Shaders" /I "package\Shaders" /Fo "build\ALL\l3a-regression\gp_mesh_deferred_vs_%1.bin" "features\GPUParticles\Shaders\GPUParticles\MeshDeferredVS.hlsl" >> "%LOG%" 2>&1
echo MESH_DEFERRED_VS_%1_EXIT=%ERRORLEVEL% >> "%LOG%"
exit /b 0

:CHECK_MESH_DEFERRED_PS
set "MESH_NATIVE_DEFINES="
if "%1" == "1" set "MESH_NATIVE_DEFINES=%MESH_NATIVE_DEFINES% /D LIGHT_LIMIT_FIX=1"
if "%2" == "1" set "MESH_NATIVE_DEFINES=%MESH_NATIVE_DEFINES% /D IBL=1"
if "%3" == "1" set "MESH_NATIVE_DEFINES=%MESH_NATIVE_DEFINES% /D SKYLIGHTING=1"
if "%4" == "1" set "MESH_NATIVE_DEFINES=%MESH_NATIVE_DEFINES% /D VOLUMETRIC_SHADOWS=1"
if "%5" == "1" set "MESH_NATIVE_DEFINES=%MESH_NATIVE_DEFINES% /D SCREEN_SPACE_SHADOWS=1"
if "%6" == "1" set "MESH_NATIVE_DEFINES=%MESH_NATIVE_DEFINES% /D TERRAIN_SHADOWS=1"
if "%7" == "1" set "MESH_NATIVE_DEFINES=%MESH_NATIVE_DEFINES% /D CLOUD_SHADOWS=1"
if "%8" == "1" set "MESH_NATIVE_DEFINES=%MESH_NATIVE_DEFINES% /D EXP_HEIGHT_FOG=1"
if "%9" == "1" set "MESH_NATIVE_DEFINES=%MESH_NATIVE_DEFINES% /D ISL=1"
"%FXC%" /nologo /O3 /Ges /T ps_5_0 /E main /D WINPC /D DX11 /D PSHADER %MESH_NATIVE_DEFINES% /I "features\GPUParticles\Shaders" /I "package\Shaders" /I "features\IBL\Shaders" /I "features\Skylighting\Shaders" /I "features\Volumetric Shadows\Shaders" /I "features\Exponential Height Fog\Shaders" /I "features\Light Limit Fix\Shaders" /I "features\Inverse Square Lighting\Shaders" /I "features\Dynamic Cubemaps\Shaders" /I "features\Screen-Space Shadows\Shaders" /I "features\Terrain Shadows\Shaders" /I "features\Cloud Shadows\Shaders" /Fo "build\ALL\l3a-regression\gp_mesh_deferred_ps_%1%2%3%4%5%6%7%8%9.bin" "features\GPUParticles\Shaders\GPUParticles\MeshDeferredPS.hlsl" >> "%LOG%" 2>&1
echo MESH_DEFERRED_PS_%1%2%3%4%5%6%7%8%9_EXIT=%ERRORLEVEL% >> "%LOG%"
exit /b 0

:CHECK_MESH_DEFERRED_DEPTH_PS
set "MESH_NATIVE_DEFINES="
if "%1" == "1" set "MESH_NATIVE_DEFINES=%MESH_NATIVE_DEFINES% /D LIGHT_LIMIT_FIX=1"
if "%2" == "1" set "MESH_NATIVE_DEFINES=%MESH_NATIVE_DEFINES% /D IBL=1"
if "%3" == "1" set "MESH_NATIVE_DEFINES=%MESH_NATIVE_DEFINES% /D SKYLIGHTING=1"
if "%4" == "1" set "MESH_NATIVE_DEFINES=%MESH_NATIVE_DEFINES% /D VOLUMETRIC_SHADOWS=1"
if "%5" == "1" set "MESH_NATIVE_DEFINES=%MESH_NATIVE_DEFINES% /D SCREEN_SPACE_SHADOWS=1"
if "%6" == "1" set "MESH_NATIVE_DEFINES=%MESH_NATIVE_DEFINES% /D TERRAIN_SHADOWS=1"
if "%7" == "1" set "MESH_NATIVE_DEFINES=%MESH_NATIVE_DEFINES% /D CLOUD_SHADOWS=1"
if "%8" == "1" set "MESH_NATIVE_DEFINES=%MESH_NATIVE_DEFINES% /D EXP_HEIGHT_FOG=1"
if "%9" == "1" set "MESH_NATIVE_DEFINES=%MESH_NATIVE_DEFINES% /D ISL=1"
"%FXC%" /nologo /O3 /Ges /T ps_5_0 /E main /D WINPC /D DX11 /D PSHADER %MESH_NATIVE_DEFINES% /I "features\GPUParticles\Shaders" /I "package\Shaders" /I "features\IBL\Shaders" /I "features\Skylighting\Shaders" /I "features\Volumetric Shadows\Shaders" /I "features\Exponential Height Fog\Shaders" /I "features\Light Limit Fix\Shaders" /I "features\Inverse Square Lighting\Shaders" /I "features\Dynamic Cubemaps\Shaders" /I "features\Screen-Space Shadows\Shaders" /I "features\Terrain Shadows\Shaders" /I "features\Cloud Shadows\Shaders" /Fo "build\ALL\l3a-regression\gp_mesh_deferred_depth_ps_%1%2%3%4%5%6%7%8%9.bin" "features\GPUParticles\Shaders\GPUParticles\MeshDeferredDepthPS.hlsl" >> "%LOG%" 2>&1
echo MESH_DEFERRED_DEPTH_PS_%1%2%3%4%5%6%7%8%9_EXIT=%ERRORLEVEL% >> "%LOG%"
exit /b 0

:CHECK_MESH_DEFERRED_COVERAGE_PS
set "MESH_NATIVE_DEFINES="
if "%1" == "1" set "MESH_NATIVE_DEFINES=%MESH_NATIVE_DEFINES% /D LIGHT_LIMIT_FIX=1"
if "%2" == "1" set "MESH_NATIVE_DEFINES=%MESH_NATIVE_DEFINES% /D IBL=1"
if "%3" == "1" set "MESH_NATIVE_DEFINES=%MESH_NATIVE_DEFINES% /D SKYLIGHTING=1"
if "%4" == "1" set "MESH_NATIVE_DEFINES=%MESH_NATIVE_DEFINES% /D VOLUMETRIC_SHADOWS=1"
if "%5" == "1" set "MESH_NATIVE_DEFINES=%MESH_NATIVE_DEFINES% /D SCREEN_SPACE_SHADOWS=1"
if "%6" == "1" set "MESH_NATIVE_DEFINES=%MESH_NATIVE_DEFINES% /D TERRAIN_SHADOWS=1"
if "%7" == "1" set "MESH_NATIVE_DEFINES=%MESH_NATIVE_DEFINES% /D CLOUD_SHADOWS=1"
if "%8" == "1" set "MESH_NATIVE_DEFINES=%MESH_NATIVE_DEFINES% /D EXP_HEIGHT_FOG=1"
if "%9" == "1" set "MESH_NATIVE_DEFINES=%MESH_NATIVE_DEFINES% /D ISL=1"
"%FXC%" /nologo /O3 /Ges /T ps_5_0 /E main /D WINPC /D DX11 /D PSHADER /D GPUPARTICLES_MESH_DEPTH_COVERAGE=1 %MESH_NATIVE_DEFINES% /I "features\GPUParticles\Shaders" /I "package\Shaders" /I "features\IBL\Shaders" /I "features\Skylighting\Shaders" /I "features\Volumetric Shadows\Shaders" /I "features\Exponential Height Fog\Shaders" /I "features\Light Limit Fix\Shaders" /I "features\Inverse Square Lighting\Shaders" /I "features\Dynamic Cubemaps\Shaders" /I "features\Screen-Space Shadows\Shaders" /I "features\Terrain Shadows\Shaders" /I "features\Cloud Shadows\Shaders" /Fo "build\ALL\l3a-regression\gp_mesh_deferred_coverage_ps_%1%2%3%4%5%6%7%8%9.bin" "features\GPUParticles\Shaders\GPUParticles\MeshDeferredDepthPS.hlsl" >> "%LOG%" 2>&1
echo MESH_DEFERRED_COVERAGE_PS_%1%2%3%4%5%6%7%8%9_EXIT=%ERRORLEVEL% >> "%LOG%"
exit /b 0

:CHECK_DEFERRED_COMPOSITE_CS
set "COMPOSITE_DEFINES="
if "%1" == "1" set "COMPOSITE_DEFINES=%COMPOSITE_DEFINES% /D INTERIOR"
if "%2" == "1" set "COMPOSITE_DEFINES=%COMPOSITE_DEFINES% /D DYNAMIC_CUBEMAPS"
if "%3" == "1" set "COMPOSITE_DEFINES=%COMPOSITE_DEFINES% /D SKYLIGHTING"
if "%4" == "1" set "COMPOSITE_DEFINES=%COMPOSITE_DEFINES% /D SSGI"
if "%5" == "1" set "COMPOSITE_DEFINES=%COMPOSITE_DEFINES% /D IBL"
if "%6" == "1" set "COMPOSITE_DEFINES=%COMPOSITE_DEFINES% /D TERRAIN_BLENDING"
if "%7" == "1" set "COMPOSITE_DEFINES=%COMPOSITE_DEFINES% /D DEFERRED_SURFACE_COMPOSITION"
"%FXC%" /nologo /O3 /Ges /T cs_5_0 /E main /D WINPC /D DX11 /D COMPUTESHADER %COMPOSITE_DEFINES% /I "package\Shaders" /I "features\IBL\Shaders" /I "features\Skylighting\Shaders" /Fo "build\ALL\l3a-regression\deferred_composite_cs_%1%2%3%4%5%6%7.bin" "package\Shaders\DeferredCompositeCS.hlsl" >> "%LOG%" 2>&1
echo DEFERRED_COMPOSITE_CS_%1%2%3%4%5%6%7_EXIT=%ERRORLEVEL% >> "%LOG%"
exit /b 0

:CHECK_SURFACE_SSS_CS
set "SURFACE_SSS_DEFINES=%~2"
if "%3" == "1" set "SURFACE_SSS_DEFINES=%SURFACE_SSS_DEFINES% /D DEFERRED_SURFACE_COMPOSITION=1"
"%FXC%" /nologo /O3 /Ges /T cs_5_0 /E main /D WINPC /D DX11 /D COMPUTESHADER %SURFACE_SSS_DEFINES% /I "package\Shaders" /I "features\Subsurface Scattering\Shaders" /Fo "build\ALL\l3a-regression\sss_%1_%3_cs.bin" "features\Subsurface Scattering\Shaders\SubsurfaceScattering\SeparableSSSCS.hlsl" >> "%LOG%" 2>&1
echo SSS_%1_%3_CS_EXIT=%ERRORLEVEL% >> "%LOG%"
exit /b 0

:CHECK_TERRAIN_DEPTH_CS
"%FXC%" /nologo /O3 /Ges /T cs_5_0 /E main /D WINPC /D DX11 /D COMPUTESHADER %~2 /I "package\Shaders" /I "features\Terrain Blending\Shaders" /Fo "build\ALL\l3a-regression\terrain_%1_cs.bin" "features\Terrain Blending\Shaders\TerrainBlending\DepthBlend.hlsl" >> "%LOG%" 2>&1
echo TERRAIN_%1_CS_EXIT=%ERRORLEVEL% >> "%LOG%"
exit /b 0

:CHECK_SURFACE_COMPOSITION_BRIDGE
"%FXC%" /nologo /O3 /Ges /WX /T %2 /E %1 %~3 /I "package\Shaders" /Fo "build\ALL\l3a-regression\surface_composition_bridge_%1.bin" "package\Shaders\Common\SurfaceCompositionBridge.hlsl" >> "%LOG%" 2>&1
echo SURFACE_COMPOSITION_BRIDGE_%1_EXIT=%ERRORLEVEL% >> "%LOG%"
exit /b 0
