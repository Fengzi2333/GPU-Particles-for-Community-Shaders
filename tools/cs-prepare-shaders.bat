@echo off
rem ============================================================
rem  Refresh the packaged shader tree from the working copies.
rem
rem  Why this exists: the CommunityShaders target's POST_BUILD step
rem  copies only the DLL and PDB into build\ALL\aio, so editing an
rem  .hlsl under features\...\Shaders has no effect on what the game
rem  compiles until the shaders are packaged. docs/PLAN.md section 23
rem  records the same trap ("shaders are not in the DLL"), and the
rem  project does not define the COPY_SHADERS target, so the packaging
rem  step has to be reached through prepare_shaders (which depends on
rem  copy_shaders.stamp).
rem
rem  Use it after any shader edit, before launching the game:
rem    tools\cs-prepare-shaders.bat
rem  Output goes straight to the console; read the last lines there.
rem ============================================================
setlocal
cd /d "d:\Documents\SSEMod\NewMod\CommunityShaders"

if not defined VCPKG_ROOT set "VCPKG_ROOT=C:\Program Files\Microsoft Visual Studio\18\Community\VC\vcpkg"

call "C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvars64.bat" > nul 2>&1

echo === PREPARE SHADERS ===
echo SRC=%CD%
cmake --build build\ALL --config Release --target prepare_shaders
set "RC=%ERRORLEVEL%"
echo PREPARE_SHADERS_EXIT=%RC%
echo === PREPARE SHADERS DONE ===
exit /b %RC%
