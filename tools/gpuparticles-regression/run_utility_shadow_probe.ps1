$ErrorActionPreference = 'Stop'
$root = Resolve-Path (Join-Path $PSScriptRoot '../..')
Push-Location $root
try {
 . "$PSScriptRoot\legacy_regression_paths.ps1"
 $build = Resolve-LegacyRegressionBuildDirectory 'tools/gpuparticles-regression/build/utility-shadow'
 New-Item -ItemType Directory -Force $build | Out-Null
 $fxc = 'C:\Program Files (x86)\Windows Kits\10\bin\10.0.26100.0\x64\fxc.exe'
 & $fxc /nologo /T cs_5_0 /E main /I 'CommunityShaders/package/Shaders' /Fo "$build/probe.cso" 'CommunityShaders/features/GPUParticles/Shaders/GPUParticles/UtilityShadowProbeCS.hlsl'
 if ($LASTEXITCODE -ne 0) { throw 'production CS compile failed' }
 & $fxc /nologo /T ps_5_0 /E main /D PSHADER /D RENDER_SHADOWMASK /D RENDER_DEPTH /D SHADOWFILTER=2 /I 'CommunityShaders/build/ALL/aio/Shaders' /Fo "$build/utility.cso" 'CommunityShaders/package/Shaders/Utility.hlsl'
 if ($LASTEXITCODE -ne 0) { throw 'official Utility compile failed' }
 Import-Module 'C:\Program Files\Microsoft Visual Studio\18\Community\Common7\Tools\Microsoft.VisualStudio.DevShell.dll'
 Enter-VsDevShell -VsInstallPath 'C:\Program Files\Microsoft Visual Studio\18\Community' -SkipAutomaticLocation -DevCmdArguments '-arch=x64 -host_arch=x64' | Out-Null
 & cl.exe /nologo /EHsc /std:c++17 /O2 'tools/gpuparticles-regression/utility_shadow_probe.cpp' "/Fo:$build/probe.obj" "/Fe:$build/probe.exe" /link d3d11.lib d3dcompiler.lib dxguid.lib
 if ($LASTEXITCODE -ne 0) { throw 'host compile failed' }
 & "$build/probe.exe"
 if ($LASTEXITCODE -ne 0) { throw 'production GPU probe failed' }
} finally { Pop-Location }
