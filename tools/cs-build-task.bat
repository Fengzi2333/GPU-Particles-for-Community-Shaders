@echo off
rem ============================================================
rem  Per-task incremental compile check for the GPUParticles work.
rem
rem  Only builds the CommunityShaders project of the already
rem  configured AIO tree, which is the fast "does it compile with
rem  zero diagnostics" gate between the three direction-A tasks.
rem
rem  Why not tools\cs-build-devfast.bat: the Dev-Fast preset has its
rem  own binary dir (build\Dev-Fast) and needs a one time
rem  `cmake --preset=Dev-Fast` run before it can build. This script
rem  reuses the configure that already exists instead.
rem
rem  Shader packaging is not covered here; run tools\cs-build-aio.bat
rem  once all tasks are green.
rem
rem  Output goes straight to the console: nothing is redirected and no log
rem  file is written or left in the repository, so there is exactly one place
rem  to read the result - the screen (or whatever captured this terminal).
rem  Read the compiler diagnostics and the final TASK_BUILD_EXIT= line there.
rem ============================================================
setlocal
cd /d "d:\Documents\SSEMod\NewMod\CommunityShaders"

if not defined VCPKG_ROOT set "VCPKG_ROOT=C:\Program Files\Microsoft Visual Studio\18\Community\VC\vcpkg"

call "C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvars64.bat" > nul 2>&1

echo === TASK BUILD ===
echo SRC=%CD%
cmake --build build\ALL --config Release --target CommunityShaders
set "RC=%ERRORLEVEL%"
echo TASK_BUILD_EXIT=%RC%
echo === TASK BUILD DONE ===
exit /b %RC%
