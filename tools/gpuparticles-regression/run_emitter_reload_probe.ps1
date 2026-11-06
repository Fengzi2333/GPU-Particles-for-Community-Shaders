$ErrorActionPreference = 'Stop'
$dir = Split-Path -Parent $MyInvocation.MyCommand.Path
$cs = (Resolve-Path (Join-Path $dir '..\..\CommunityShaders')).Path
$build = Join-Path $cs 'build\ALL\emitter-reload-tests'
New-Item -ItemType Directory -Path $build -Force | Out-Null
$text = [IO.File]::ReadAllText("$cs\src\Features\GPUParticles.cpp")
function Slice([string]$Start, [string]$End, [int]$Offset = 0) {
    $a = $text.IndexOf($Start, $Offset, [StringComparison]::Ordinal)
    $b = $text.IndexOf($End, $a + $Start.Length, [StringComparison]::Ordinal)
    if ($a -lt 0 -or $b -le $a) { throw "Production extraction failed: $Start / $End" }
    $text.Substring($a, $b - $a)
}
$load = Slice 'void GPUParticles::LoadEmitters(bool a_reloadAssets)' '// The emitter folder is looked for'
$load += 'emitters = disk;'
$load += Slice 'const uint32_t capacity = GetParticleCapacity();' 'logger::info("[GPU Particles] Loaded'
# Execute the real post-load binding and asset-resolution callsites; only their
# engine/I/O implementations are stubbed, not their presence or ordering here.
$load += Slice '// Re-resolve the panel''s node attachments against the definitions that were just built.' 'std::string GPUParticles::NormalizeAssetPath('
$draw = Slice 'if (!loaded || !settings.Enabled)' 'if (emitters.empty() || !particleBuffer' ($text.IndexOf('bool GPUParticles::PrepareParticleUpdate()'))
$draw = $draw.Replace('return false;', 'return;')
# Resource-preparation unit only; full Early/Ensure/DrawForPostProcess is executed by particle_frame_lifecycle_probe.
$draw = "void GPUParticles::PrepareUpdateResources() {`n$draw`n++continued;`n}`n"
$create = Slice 'void GPUParticles::CreateParticleBuffer()' 'D3D11_BUFFER_DESC bufferDesc{};'
$create += Slice 'eastl::vector<ParticleData> initialState(totalSlots);' 'D3D11_SUBRESOURCE_DATA initialData{};'
$create += Slice 'eastl::vector<uint32_t> initialDeadList(totalSlots);' 'D3D11_SUBRESOURCE_DATA deadListData{};'
$create += Slice 'eastl::vector<uint32_t> initialDeadCount(emitterCount, 0);' 'D3D11_SUBRESOURCE_DATA deadCountData{};'
# Only I/O and D3D creation are stubbed: execute production initializers and commit paths.
$create += '++rebuilds; pool = initialState; freeSlots = initialDeadList; heads = initialDeadCount; if (failCreate) throw std::runtime_error("injected GPU failure");' + "`n"
$create += Slice 'bufferCapacity = totalSlots;' 'void GPUParticles::CreateSortResources()'
$slots = Slice 'uint32_t GPUParticles::ComputeTotalSlots() const' 'GPUParticles::EmitterData GPUParticles::BuildEmitterData('
$fixture = $slots + $load + $create + $draw
$header = [IO.File]::ReadAllText("$cs\src\Features\GPUParticles.h")
$state = [regex]::Match($header, '(?m)^\s*bool particlePoolRebuildPending = false;').Value
# Before the fix this declaration is absent; the RED fixture supplies only storage,
# never the missing invalidation behavior. After the fix use production storage verbatim.
if (!$state) { $state = 'bool particlePoolRebuildPending = false;' }
[IO.File]::WriteAllText("$build\emitter_reload_state.h", $state, (New-Object Text.UTF8Encoding($false)))
New-Item -ItemType Directory -Path "$build\GPUParticles", "$build\Common" -Force | Out-Null
Copy-Item "$cs\features\GPUParticles\Shaders\GPUParticles\EmitCS.hlsl" "$build\EmitCS.hlsl"
Copy-Item "$cs\features\GPUParticles\Shaders\GPUParticles\GPUParticles.hlsli" "$build\GPUParticles\GPUParticles.hlsli"
Copy-Item "$cs\package\Shaders\Common\Random.hlsli" "$build\Common\Random.hlsli"
[IO.File]::WriteAllText("$build\emitter_reload_under_test.h", $fixture, (New-Object Text.UTF8Encoding($false)))
$vs = 'C:\Program Files\Microsoft Visual Studio\18\Community'
Import-Module (Join-Path $vs 'Common7\Tools\Microsoft.VisualStudio.DevShell.dll')
Enter-VsDevShell -VsInstallPath $vs -SkipAutomaticLocation -DevCmdArguments '-arch=x64 -host_arch=x64' | Out-Null
Push-Location $build
try {
    # Persistent negative control removes only the new Draw admission term in a
    # generated fixture. Never rewrite or roll back production sources.
    $negative = $fixture.Replace('particlePoolRebuildPending || ', '')
    if ($negative -eq $fixture) { throw 'Missing new production admission term' }
    [IO.File]::WriteAllText("$build\emitter_reload_under_test.h", $negative, (New-Object Text.UTF8Encoding($false)))
    & cl.exe /nologo /EHsc /std:c++20 /W4 /WX /I "$build" "$dir\emitter_reload_probe.cpp" /Fe:emitter-reload-negative.exe /link d3d11.lib d3dcompiler.lib
    if ($LASTEXITCODE -ne 0) { throw 'Negative control did not compile (not behavior RED)' }
    $negativeOutput = & .\emitter-reload-negative.exe 2>&1
    $negativeExit = $LASTEXITCODE
    $negativeOutput | Write-Output
    if ($negativeExit -eq 0 -or ($negativeOutput -join "`n") -notmatch 'same-count same-total reload must rebuild old full pool') { throw 'Negative control did not reject old admission behavior' }
    Write-Output 'RED confirmed: old size/count-only Draw admission retains the old full pool'
    [IO.File]::WriteAllText("$build\emitter_reload_under_test.h", $fixture, (New-Object Text.UTF8Encoding($false)))
    & cl.exe /nologo /EHsc /std:c++20 /W4 /WX /I "$build" "$dir\emitter_reload_probe.cpp" /Fe:emitter-reload.exe /link d3d11.lib d3dcompiler.lib
    if ($LASTEXITCODE -ne 0) { throw 'Emitter reload fixture compilation failed (not behavior RED)' }
    & .\emitter-reload.exe
    if ($LASTEXITCODE -ne 0) { throw 'Emitter reload behavior failed' }
} finally {
    [IO.File]::WriteAllText("$build\emitter_reload_under_test.h", $fixture, (New-Object Text.UTF8Encoding($false)))
    Pop-Location
}
exit 0
