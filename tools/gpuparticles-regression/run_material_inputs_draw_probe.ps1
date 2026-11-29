param([switch]$FaultIndex, [switch]$FaultCompose)
$ErrorActionPreference = 'Stop'
$dir = Split-Path -Parent $MyInvocation.MyCommand.Path
$cs = (Resolve-Path (Join-Path $dir '..\..\CommunityShaders')).Path
. "$dir\legacy_regression_paths.ps1"
$build = Resolve-LegacyRegressionBuildDirectory (Join-Path $cs 'build\ALL\material-inputs-draw-tests')
New-Item -ItemType Directory -Path $build -Force | Out-Null
$vs = 'C:\Program Files\Microsoft Visual Studio\18\Community'
Import-Module (Join-Path $vs 'Common7\Tools\Microsoft.VisualStudio.DevShell.dll')
Enter-VsDevShell -VsInstallPath $vs -SkipAutomaticLocation -DevCmdArguments '-arch=x64 -host_arch=x64' | Out-Null
$fxc = 'C:\Program Files (x86)\Windows Kits\10\bin\10.0.26100.0\x64\fxc.exe'
# Normal run compiles real PS unchanged with runtime's defines/root-relative includes.
$pixelSource = "$cs\features\GPUParticles\Shaders\GPUParticles\RenderPS.hlsl"
if ($FaultCompose) {
 # Fault injection changes a BUILD COPY only, never a shared production header.
 # This is not a substring assertion: the generated faulty PS is executed on WARP.
 $source = [IO.File]::ReadAllText($pixelSource)
 $anchor = 'tintStage = material;'
 if (($source.Split(@($anchor), [StringSplitOptions]::None)).Length -ne 2) { throw 'compose fault injection point changed' }
 $pixelSource = Join-Path $build 'render-ps-compose-fault.hlsl'
 [IO.File]::WriteAllText($pixelSource, $source.Replace($anchor, 'material.rgb *= 2.0f; tintStage = material;'), (New-Object Text.UTF8Encoding($false)))
}
& $fxc /nologo /T ps_5_0 /E main /D PSHADER /I "$cs\features\GPUParticles\Shaders" /I "$cs\package\Shaders" /I "$cs\features\Exponential Height Fog\Shaders" /I "$cs\build\ALL\aio\Shaders" /Fo "$build\render-ps.bin" $pixelSource
if ($LASTEXITCODE -ne 0) { throw 'real RenderPS compilation failed' }
foreach ($entry in @('main','layoutmain')) {
 & $fxc /nologo /T vs_5_0 /E $entry /I "$cs\features\GPUParticles\Shaders" /I "$cs\package\Shaders" /I "$cs\features\Exponential Height Fog\Shaders" /I "$cs\build\ALL\aio\Shaders" /Fo "$build\$entry.bin" "$dir\material_inputs_draw_probe.hlsl"
 if ($LASTEXITCODE -ne 0) { throw "test geometry/reflection VS compilation failed: $entry" }
}
Push-Location $build
try {
 & cl.exe /nologo /EHsc /std:c++17 /W4 /WX /I "$cs\src\Features" "$dir\material_inputs_draw_probe.cpp" /Fe:material-inputs-draw.exe /link d3d11.lib d3dcompiler.lib dxguid.lib
 if ($LASTEXITCODE -ne 0) { throw 'offscreen host compilation failed' }
 $arguments = @("$build\main.bin","$build\render-ps.bin","$build\layoutmain.bin")
 if ($FaultIndex) { $arguments += 'fault-index' }
 & .\material-inputs-draw.exe @arguments
 exit $LASTEXITCODE
} finally { Pop-Location }
