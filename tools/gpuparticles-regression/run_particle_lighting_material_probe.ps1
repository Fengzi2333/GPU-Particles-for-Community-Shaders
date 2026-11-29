$ErrorActionPreference = 'Stop'
$dir = Split-Path -Parent $MyInvocation.MyCommand.Path
$root = (Resolve-Path (Join-Path $dir '..\..')).Path
$cs = Join-Path $root 'CommunityShaders'
. "$dir\legacy_regression_paths.ps1"
$build = Resolve-LegacyRegressionBuildDirectory (Join-Path $cs 'build\ALL\lighting-architecture\task3-tests')
New-Item -ItemType Directory -Path $build -Force | Out-Null
# A test-only kernel calls the real material composition, driven by CPU EffectiveLit.
$kernel = @'
#include "GPUParticles/ParticleLightingComposition.hlsli"
cbuffer Parameters : register(b0) { float effectiveLit; float emissive; float2 unused; };
RWStructuredBuffer<float4> Result : register(u0);
[numthreads(1,1,1)] void main() {
 Result[0] = GPUParticles_ApplyLighting(float4(.2,.3,.4,.6),float3(2,3,4),effectiveLit,emissive);
}
'@
[IO.File]::WriteAllText((Join-Path $build 'frame-material.hlsl'), $kernel, (New-Object Text.UTF8Encoding($false)))
$vs = 'C:\Program Files\Microsoft Visual Studio\18\Community'
Import-Module (Join-Path $vs 'Common7\Tools\Microsoft.VisualStudio.DevShell.dll')
Enter-VsDevShell -VsInstallPath $vs -SkipAutomaticLocation -DevCmdArguments '-arch=x64 -host_arch=x64' | Out-Null
$fxc = 'C:\Program Files (x86)\Windows Kits\10\bin\10.0.26100.0\x64\fxc.exe'
& $fxc /nologo /T cs_5_0 /E main /I "$cs\features\GPUParticles\Shaders" /Fo "$build\frame-material.bin" "$build\frame-material.hlsl"
if ($LASTEXITCODE -ne 0) { throw 'material kernel compilation failed' }
Push-Location $build
try {
 & cl.exe /nologo /EHsc /std:c++17 /W4 /WX /I "$cs\src\Features" "$dir\particle_lighting_material_probe.cpp" /Fe:frame-material.exe /link d3d11.lib
 if ($LASTEXITCODE -ne 0) { throw 'frame material probe compilation failed' }
 & .\frame-material.exe "$build\frame-material.bin"
 exit $LASTEXITCODE
} finally { Pop-Location }
