$ErrorActionPreference = 'Stop'
$dir = Split-Path -Parent $MyInvocation.MyCommand.Path
$root = (Resolve-Path (Join-Path $dir '..\..')).Path
$cs = Join-Path $root 'CommunityShaders'
$build = Join-Path $cs 'build\ALL\shader-retry-regression'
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
$clear = Slice-Source 'void GPUParticles::ClearShaderCache()' 'void GPUParticles::DataLoaded()'
$reset = Slice-Source 'void GPUParticles::Reset()' 'void GPUParticles::ClearShaderCache()'
$setup = Slice-Source 'void GPUParticles::SetupResources()' 'CreateParticleBuffer();'
$setup += "`n}`n"
$draw = $text.IndexOf('void GPUParticles::Draw()', [StringComparison]::Ordinal)
$a = $text.IndexOf('if (!renderVS || !renderPS || !simulateCS || !emitCS)', $draw, [StringComparison]::Ordinal)
$b = $text.IndexOf('// Frustum culling is disabled again', $a, [StringComparison]::Ordinal)
if ($draw -lt 0 -or $a -le $draw -or $b -le $a) { throw 'Actual Draw shader-admission block missing' }
$step = "void GPUParticles::FrameStep() {`n" + $text.Substring($a, $b - $a) + "`n++drawVisits;`n}`n"
[IO.File]::WriteAllText((Join-Path $build 'particle_shader_retry_under_test.h'), ($create + $clear + $reset + $setup + $step), (New-Object Text.UTF8Encoding($false)))
$vs = 'C:\Program Files\Microsoft Visual Studio\18\Community'
Import-Module (Join-Path $vs 'Common7\Tools\Microsoft.VisualStudio.DevShell.dll')
Enter-VsDevShell -VsInstallPath $vs -SkipAutomaticLocation -DevCmdArguments '-arch=x64 -host_arch=x64' | Out-Null
Push-Location $build
try {
    & cl.exe /nologo /EHsc /std:c++20 /W4 /WX /I "$build" "$dir\particle_shader_retry_probe.cpp" /Fe:"$build\particle_shader_retry.exe"
    if ($LASTEXITCODE -ne 0) { throw 'Shader-retry fixture did not compile' }
    & "$build\particle_shader_retry.exe"
    if ($LASTEXITCODE -ne 0) { throw 'Shader-retry behavior failed' }
} finally { Pop-Location }
exit 0
