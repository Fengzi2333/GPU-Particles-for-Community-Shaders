$ErrorActionPreference = 'Stop'
$dir = Split-Path -Parent $MyInvocation.MyCommand.Path
$root = (Resolve-Path (Join-Path $dir '..\..')).Path
$cs = Join-Path $root 'CommunityShaders'
. "$dir\legacy_regression_paths.ps1"
$build = Resolve-LegacyRegressionBuildDirectory (Join-Path $cs 'build\ALL\lighting-architecture\task3-tests')
New-Item -ItemType Directory -Path $build -Force | Out-Null
$source = [IO.File]::ReadAllText((Join-Path $cs 'src\Features\GPUParticlesPointLighting.h'))
$start = $source.IndexOf('namespace ParticlePointDetail', [StringComparison]::Ordinal)
if ($start -lt 0) { throw 'production point namespace missing' }
$encoding=New-Object Text.UTF8Encoding($false)
$plans=[IO.File]::ReadAllText("$cs\src\Features\GPUParticlesMeshIntegrationPoint.h")
$types='namespace GPUParticlesMesh::Integration {'+"`n"
foreach($name in @('PointCenterPlan','PointAllocationPlan')) {
    $a=$plans.IndexOf("struct $name",[StringComparison]::Ordinal)
    $b=$plans.IndexOf('};',$a,[StringComparison]::Ordinal)
    if($a -lt 0 -or $b -le $a){throw "Missing real point plan: $name"}
    $types+=$plans.Substring($a,$b+2-$a)+"`n"
}
[IO.File]::WriteAllText("$build\point_legacy_plans_under_test.h",$types+"}`n",$encoding)
$integration=[IO.File]::ReadAllText("$cs\src\Features\GPUParticlesMeshIntegration.h")
$a=$integration.IndexOf('bool GPUParticles::LegacyWantsPointLighting() const',[StringComparison]::Ordinal)
$b=$integration.IndexOf('bool GPUParticles::MeshWantsPointLighting() const',$a,[StringComparison]::Ordinal)
if($a -lt 0 -or $b -le $a){throw 'Real Legacy point demand/partition extraction missing'}
[IO.File]::WriteAllText((Join-Path $build 'particle_lighting_point_execution_under_test.h'), $integration.Substring($a,$b-$a)+$source.Substring($start), $encoding)
$vs = 'C:\Program Files\Microsoft Visual Studio\18\Community'
Import-Module (Join-Path $vs 'Common7\Tools\Microsoft.VisualStudio.DevShell.dll')
Enter-VsDevShell -VsInstallPath $vs -SkipAutomaticLocation -DevCmdArguments '-arch=x64 -host_arch=x64' | Out-Null
Push-Location $build
try {
 & cl.exe /nologo /EHsc /std:c++17 /W4 /WX /I "$build" /I "$cs\src\Features" "$dir\particle_lighting_point_execution_probe.cpp" /Fe:point-execution.exe /link d3d11.lib d3dcompiler.lib
 if ($LASTEXITCODE -ne 0) { throw 'point execution probe compilation failed' }
 & .\point-execution.exe
 exit $LASTEXITCODE
} finally { Pop-Location }
