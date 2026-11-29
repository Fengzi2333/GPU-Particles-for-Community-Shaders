$ErrorActionPreference = 'Stop'
$dir = Split-Path -Parent $MyInvocation.MyCommand.Path
$root = (Resolve-Path (Join-Path $dir '..\..')).Path
. "$dir\legacy_regression_paths.ps1"
$build = Resolve-LegacyRegressionBuildDirectory (Join-Path $root 'CommunityShaders\build\ALL\l3b-shadow-hook-probe')
New-Item -ItemType Directory -Path $build -Force | Out-Null
$source = [IO.File]::ReadAllText((Join-Path $root 'CommunityShaders\src\Hooks.cpp'))
# Share only the enum, not the native receiver/Decal implementation: this is a non-Mesh host.
$receiverSource = [IO.File]::ReadAllText((Join-Path $root 'CommunityShaders\src\DeferredSurfaceShadowReceiver.h'))
$drawKind = [regex]::Matches($receiverSource, 'enum class DrawKind\s*\{[^}]+\};')
if ($drawKind.Count -ne 1) { throw 'receiver DrawKind declaration missing/duplicated' }
[IO.File]::WriteAllText((Join-Path $build 'l3b_shadow_hook_draw_kind.h'), "namespace DeferredSurfaceShadowReceiver {`n" + $drawKind[0].Value + "`n}`n", [Text.UTF8Encoding]::new($false))
$names = @('UtilityProbeDraw', 'UtilityProbeDrawIndexed', 'UtilityProbeDrawInstanced', 'UtilityProbeDrawIndexedInstanced', 'UtilityProbeDrawAuto', 'UtilityProbeDrawIndirect', 'ParticleShadowClearDepthStencilView', 'ParticleShadowCopySubresourceRegion', 'ParticleShadowCopyResource', 'ParticleShadowUpdateSubresource', 'ParticleShadowResolveSubresource', 'ParticleShadowExecuteCommandList')
$installGate = [regex]::Matches($source, 'static bool particleShadowHooksInstalled = false;')
if ($installGate.Count -ne 1) { throw 'shadow hook install gate missing/duplicated' }
$extracted = $installGate[0].Value + "`n"
foreach ($name in $names) {
    $pattern = '(?s)(?:template\s*<\s*int\s+Tag\s*>\s*)?struct\s+' + $name + '\s*\{.*?\r?\n\};'
    $matches = [regex]::Matches($source, $pattern)
    if ($matches.Count -ne 1) { throw "hook wrapper missing/duplicated: $name" }
    $extracted += "#define HAS_$name 1`n" + $matches[0].Value + "`n"
}
[IO.File]::WriteAllText((Join-Path $build 'l3b_shadow_hooks_extracted.h'), $extracted, [Text.UTF8Encoding]::new($false))
$vs = 'C:\Program Files\Microsoft Visual Studio\18\Community'
Import-Module (Join-Path $vs 'Common7\Tools\Microsoft.VisualStudio.DevShell.dll')
Enter-VsDevShell -VsInstallPath $vs -SkipAutomaticLocation -DevCmdArguments '-arch=x64 -host_arch=x64' | Out-Null
Push-Location $build
try {
    & cl.exe /nologo /EHsc /std:c++17 /W4 /WX /O2 /I $build "$dir\l3b_shadow_hook_probe.cpp" /Fe:"$build\l3b_shadow_hook_probe.exe"
    if ($LASTEXITCODE -ne 0) { throw 'hook probe compilation failed' }
    & "$build\l3b_shadow_hook_probe.exe"
    if ($LASTEXITCODE -ne 0) { throw 'hook wrapper behavior failed' }
    # Installation is a separate source contract, not a substitute for executing wrappers.
    $registrations = @(@(12, 'UtilityProbeDrawIndexed'), @(13, 'UtilityProbeDraw'), @(20, 'UtilityProbeDrawIndexedInstanced'), @(21, 'UtilityProbeDrawInstanced'), @(38, 'UtilityProbeDrawAuto'), @(39, 'UtilityProbeDrawIndirect<39>'), @(40, 'UtilityProbeDrawIndirect<40>'), @(46, 'ParticleShadowCopySubresourceRegion'), @(47, 'ParticleShadowCopyResource'), @(48, 'ParticleShadowUpdateSubresource'), @(53, 'ParticleShadowClearDepthStencilView'), @(57, 'ParticleShadowResolveSubresource'), @(58, 'ParticleShadowExecuteCommandList'))
    foreach ($registration in $registrations) {
        $pattern = 'stl::detour_vfunc<\s*' + $registration[0] + '\s*,\s*' + [regex]::Escape($registration[1]) + '\s*>\(globals::d3d::context\)'
        if ([regex]::Matches($source, $pattern).Count -ne 1) { throw "hook registration missing/duplicated: $($registration[1])" }
    }
    Write-Output 'HOOK_REGISTRATION_PASS=13'
} finally { Pop-Location }
