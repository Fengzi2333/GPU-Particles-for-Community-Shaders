param([switch]$CompileOnly)
$ErrorActionPreference = 'Stop'
$dir = Split-Path -Parent $MyInvocation.MyCommand.Path
$root = (Resolve-Path (Join-Path $dir '..\..')).Path
$cs = Join-Path $root 'CommunityShaders'
. "$dir\legacy_regression_paths.ps1"
$build = Resolve-LegacyRegressionBuildDirectory (Join-Path $cs 'build\ALL\shader-retry-regression')
New-Item -ItemType Directory -Path $build -Force | Out-Null
$text = [IO.File]::ReadAllText((Join-Path $cs 'src\Features\GPUParticles.cpp'))
function Slice-Source([string]$Start, [string]$End) {
    $a = $text.IndexOf($Start, [StringComparison]::Ordinal)
    if ($a -lt 0) { throw "Missing production start: $Start" }
    $b = $text.IndexOf($End, $a + $Start.Length, [StringComparison]::Ordinal)
    if ($b -le $a) { throw "Missing production end: $End" }
    return $text.Substring($a, $b - $a)
}
$create = Slice-Source 'void GPUParticles::CreateShaders()' "`nnamespace"
$create += Slice-Source 'void GPUParticles::CreateUpdateShaders()' 'bool GPUParticles::PrepareParticleUpdate()'
$clear = Slice-Source 'void GPUParticles::ClearShaderCache()' 'void GPUParticles::DataLoaded()'
$reset = Slice-Source 'void GPUParticles::Reset()' 'void GPUParticles::ClearShaderCache()'
$setup = Slice-Source 'void GPUParticles::SetupResources()' 'CreateParticleBuffer();'
$setup += "`n}`n"
$draw = $text.IndexOf('void GPUParticles::Draw()', [StringComparison]::Ordinal)
$a = $text.IndexOf('if (!renderVS || !renderPS || !simulateCS || !emitCS)', $draw, [StringComparison]::Ordinal)
$b = $text.IndexOf('// Frustum culling is disabled again', $a, [StringComparison]::Ordinal)
if ($draw -lt 0 -or $a -le $draw -or $b -le $a) { throw 'Actual Draw shader-admission block missing' }
# Keep the real deferred clear consumption, not an inline fake ClearShaderCache.
$consumeStart = $text.IndexOf('bool GPUParticles::PrepareParticleUpdate()')
$consumeAnchor = 'if (shaderCacheClearRequested.exchange(false, std::memory_order_acq_rel)) ApplyShaderCacheClear();'
if ($consumeStart -lt 0 -or $text.IndexOf($consumeAnchor, $consumeStart, [StringComparison]::Ordinal) -lt 0) { throw 'Actual deferred cache clear consumption missing' }
$step = "void GPUParticles::ConsumeCacheClearRequestForProbe() {`n$consumeAnchor`n}`n"
$step += "void GPUParticles::FrameStep() {`nConsumeCacheClearRequestForProbe();`n" + $text.Substring($a, $b - $a) + "`n++drawVisits;`n}`n"
# Execute the actual lazy volume compile guard independently of D3D draw plumbing.
$volumeStart = $text.IndexOf('if (!volumeRenderer.compilationAttempted)', $draw, [StringComparison]::Ordinal)
$volumeEnd = $text.IndexOf('volumeRenderer.LoadAssets(', $volumeStart, [StringComparison]::Ordinal)
if ($volumeStart -lt 0 -or $volumeEnd -le $volumeStart) { throw 'Actual volume compile admission block missing' }
$volumeStep = "void GPUParticles::VolumeFrameStep() {`nConsumeCacheClearRequestForProbe();`n" + $text.Substring($volumeStart, $volumeEnd - $volumeStart) + "`nif (volumeRenderer.vertexShader && volumeRenderer.pixelShader) ++volumeDrawVisits;`n}`n"
$renderer = [IO.File]::ReadAllText((Join-Path $cs 'src\Features\GPUParticlesVolumeRenderer.h'))
$clearStart = $renderer.IndexOf('void ClearShaders()', [StringComparison]::Ordinal)
$clearEnd = $renderer.IndexOf('/// Strict', $clearStart, [StringComparison]::Ordinal)
if ($clearStart -lt 0 -or $clearEnd -le $clearStart) { throw 'Actual volume shader clear method missing' }
$volumeClear = $renderer.Substring($clearStart, $clearEnd - $clearStart).Replace('void ClearShaders()', 'void VolumeRenderer::ClearShaders()')
[IO.File]::WriteAllText((Join-Path $build 'particle_shader_retry_under_test.h'), ($volumeClear + $create + $clear + $reset + $setup + $step + $volumeStep), (New-Object Text.UTF8Encoding($false)))
$vs = 'C:\Program Files\Microsoft Visual Studio\18\Community'
Import-Module (Join-Path $vs 'Common7\Tools\Microsoft.VisualStudio.DevShell.dll')
Enter-VsDevShell -VsInstallPath $vs -SkipAutomaticLocation -DevCmdArguments '-arch=x64 -host_arch=x64' | Out-Null
Push-Location $build
try {
    & cl.exe /nologo /EHsc /std:c++20 /W4 /WX /I "$build" "$dir\particle_shader_retry_probe.cpp" /Fe:"$build\particle_shader_retry.exe"
    if ($LASTEXITCODE -ne 0) { throw 'Shader-retry fixture did not compile' }
    if ($CompileOnly) { Write-Output 'SHADER_RETRY_COMPILE_ONLY=PASS (no behavior executed)'; exit 0 }
    & "$build\particle_shader_retry.exe"
    if ($LASTEXITCODE -ne 0) { throw 'Shader-retry behavior failed' }
} finally { Pop-Location }
exit 0
