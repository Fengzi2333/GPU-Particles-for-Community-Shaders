$ErrorActionPreference = 'Stop'
$dir = Split-Path -Parent $MyInvocation.MyCommand.Path
$root = (Resolve-Path (Join-Path $dir '..\..')).Path
$cs = Join-Path $root 'CommunityShaders'
. "$dir\legacy_regression_paths.ps1"
$build = Resolve-LegacyRegressionBuildDirectory (Join-Path $cs 'build\ALL\l3b-regression')
New-Item -ItemType Directory -Path $build -Force | Out-Null
$vs = 'C:\Program Files\Microsoft Visual Studio\18\Community'
Import-Module (Join-Path $vs 'Common7\Tools\Microsoft.VisualStudio.DevShell.dll')
Enter-VsDevShell -VsInstallPath $vs -SkipAutomaticLocation -DevCmdArguments '-arch=x64 -host_arch=x64' | Out-Null
$fxc = 'C:\Program Files (x86)\Windows Kits\10\bin\10.0.26100.0\x64\fxc.exe'
& $fxc /nologo /T cs_5_0 /E main /D COMPUTESHADER /I "$cs\features\GPUParticles\Shaders" /I "$cs\build\ALL\aio\Shaders" /Fo "$build\l3b_material.bin" "$dir\l3b_material_probe.hlsl"
if ($LASTEXITCODE -ne 0) { throw "fxc failed: $LASTEXITCODE" }
& $fxc /nologo /T cs_5_0 /E main /D COMPUTESHADER /I "$cs\features\GPUParticles\Shaders" /I "$cs\build\ALL\aio\Shaders" /Fo "$build\l3b_slot.bin" "$dir\l3b_slot_probe.hlsl"
if ($LASTEXITCODE -ne 0) { throw "sorted slot fxc failed: $LASTEXITCODE" }
foreach ($variant in @('regular','isl')) {
 $defines = @('/D', 'COMPUTESHADER')
 if ($variant -eq 'isl') { $defines += @('/D','INVERSE_SQUARE_LIGHTING') }
 & $fxc /nologo /T cs_5_0 /E main @defines /I "$cs\features\GPUParticles\Shaders" /I "$cs\build\ALL\aio\Shaders" /Fo "$build\l3b_point_$variant.bin" "$cs\features\GPUParticles\Shaders\GPUParticles\PointLightingCS.hlsl"
 if ($LASTEXITCODE -ne 0) { throw "point $variant fxc failed: $LASTEXITCODE" }
}
Push-Location $build
try {
 & cl.exe /nologo /EHsc /std:c++17 /O2 /I "$cs\src\Features" "$dir\l3b_state_probe.cpp" /Fe:"$build\l3b_state.exe"
 if ($LASTEXITCODE -ne 0) { throw "state cl failed: $LASTEXITCODE" }
 & "$build\l3b_state.exe"
 if ($LASTEXITCODE -ne 0) { throw "production state behavior failed: $LASTEXITCODE" }
 & cl.exe /nologo /EHsc /std:c++17 /O2 "$dir\l3b_point_probe.cpp" /Fe:"$build\l3b_point.exe" /link d3d11.lib d3dcompiler.lib
 if ($LASTEXITCODE -ne 0) { throw "point cl failed: $LASTEXITCODE" }
 & "$build\l3b_point.exe" "$build\l3b_point_regular.bin"
 if ($LASTEXITCODE -ne 0) { throw "point behavior failed: $LASTEXITCODE" }
 & "$build\l3b_point.exe" "$build\l3b_point_isl.bin" 'isl'
 if ($LASTEXITCODE -ne 0) { throw "ISL point behavior failed: $LASTEXITCODE" }
 & cl.exe /nologo /EHsc /std:c++17 /O2 "$dir\l3b_probe.cpp" /Fe:"$build\l3b_probe.exe" /link d3d11.lib
 if ($LASTEXITCODE -ne 0) { throw "cl failed: $LASTEXITCODE" }
 & "$build\l3b_probe.exe" "$build\l3b_material.bin"
 if ($LASTEXITCODE -ne 0) { throw "L3b material behavior failed: $LASTEXITCODE" }
 & "$build\l3b_probe.exe" "$build\l3b_slot.bin" 'sorted'
 if ($LASTEXITCODE -ne 0) { throw "L3b sorted slot behavior failed: $LASTEXITCODE" }
} finally { Pop-Location }
& "$dir\run_l3b_shadow_diagnostics_probe.ps1"
& "$dir\run_l3b_exception_probe.ps1"
& "$dir\run_l3b_boundary_probe.ps1"
& "$dir\run_l3b_write_trace_probe.ps1"
& "$dir\run_l3b_shadow_production_probe.ps1"
& "$dir\run_l3b_atlas_snapshot_probe.ps1"
& "$dir\run_l3b_shadow_hook_probe.ps1"
& "$dir\run_l3b_frozen_consumer_probe.ps1"
& "$dir\run_l3b_runtime_diagnostics_probe.ps1"
