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

set "FXC=fxc"
where fxc >nul 2>nul || set "FXC=C:\Program Files (x86)\Windows Kits\10\bin\10.0.26100.0\x64\fxc.exe"

echo === SHADER CHECK === > "%LOG%"
echo RUN=%DATE% %TIME% >> "%LOG%"
echo SRC=%CD% >> "%LOG%"
rem Record which fxc the checks below resolve to: an unquoted SDK path (the
rem fallback has spaces) used to abort every check with 9009 "not recognized",
rem which is easy to misread as a shader error. The invocations quote it now.
echo FXC=%FXC% >> "%LOG%"

"%FXC%" /nologo /T vs_5_0 /E main /I "features\GPUParticles\Shaders" /I "build\ALL\aio\Shaders" /Fo "%TEMP%\gp_check_vs.bin" "features\GPUParticles\Shaders\GPUParticles\RenderVS.hlsl" >> "%LOG%" 2>&1
echo RENDER_VS_EXIT=%ERRORLEVEL% >> "%LOG%"

rem Same file again with the compacted list indirection the culled draw path uses.
"%FXC%" /nologo /T vs_5_0 /E main /D GPUPARTICLES_VISIBLE_LIST=1 /I "features\GPUParticles\Shaders" /I "build\ALL\aio\Shaders" /Fo "%TEMP%\gp_check_vs_culled.bin" "features\GPUParticles\Shaders\GPUParticles\RenderVS.hlsl" >> "%LOG%" 2>&1
echo RENDER_VS_CULLED_EXIT=%ERRORLEVEL% >> "%LOG%"

"%FXC%" /nologo /T ps_5_0 /E main /I "features\GPUParticles\Shaders" /I "build\ALL\aio\Shaders" /Fo "%TEMP%\gp_check_ps.bin" "features\GPUParticles\Shaders\GPUParticles\RenderPS.hlsl" >> "%LOG%" 2>&1
echo RENDER_PS_EXIT=%ERRORLEVEL% >> "%LOG%"

rem Same file again with the premultiplied sprite output the Draw() loop selects for
rem emitters whose INI asks for BlendMode = Premultiplied. A define variant rather than a
rem new file, so the packaged shader set is unchanged and no feature ini bump is due -
rem but it still has to be covered here, because a typo inside that #ifdef would only
rem ever show up in game.
"%FXC%" /nologo /T ps_5_0 /E main /D GPUPARTICLES_PREMULTIPLIED=1 /I "features\GPUParticles\Shaders" /I "build\ALL\aio\Shaders" /Fo "%TEMP%\gp_check_ps_premult.bin" "features\GPUParticles\Shaders\GPUParticles\RenderPS.hlsl" >> "%LOG%" 2>&1
echo RENDER_PS_PREMULTIPLIED_EXIT=%ERRORLEVEL% >> "%LOG%"

"%FXC%" /nologo /T cs_5_0 /E main /I "features\GPUParticles\Shaders" /I "build\ALL\aio\Shaders" /Fo "%TEMP%\gp_check_cs.bin" "features\GPUParticles\Shaders\GPUParticles\SimulateCS.hlsl" >> "%LOG%" 2>&1
echo SIMULATE_CS_EXIT=%ERRORLEVEL% >> "%LOG%"

"%FXC%" /nologo /T cs_5_0 /E main /I "features\GPUParticles\Shaders" /I "build\ALL\aio\Shaders" /Fo "%TEMP%\gp_check_emit_cs.bin" "features\GPUParticles\Shaders\GPUParticles\EmitCS.hlsl" >> "%LOG%" 2>&1
echo EMIT_CS_EXIT=%ERRORLEVEL% >> "%LOG%"

"%FXC%" /nologo /T cs_5_0 /E main /I "features\GPUParticles\Shaders" /I "build\ALL\aio\Shaders" /Fo "%TEMP%\gp_check_cull_cs.bin" "features\GPUParticles\Shaders\GPUParticles\CullCS.hlsl" >> "%LOG%" 2>&1
echo CULL_CS_EXIT=%ERRORLEVEL% >> "%LOG%"

echo === DONE === >> "%LOG%"
exit /b 0
