param([switch]$CompileOnly)
$ErrorActionPreference = 'Stop'
$dir = Split-Path -Parent $MyInvocation.MyCommand.Path
$cs = (Resolve-Path (Join-Path $dir '..\..\CommunityShaders')).Path
. "$dir\legacy_regression_paths.ps1"
$build = Resolve-LegacyRegressionBuildDirectory (Join-Path $cs 'build\ALL\volume-diagnostics-tests')
New-Item -ItemType Directory -Path $build -Force | Out-Null
$source = [IO.File]::ReadAllText("$cs\src\Features\GPUParticles.cpp")
$start = $source.IndexOf('volumeVisibilityAttempt.spriteMismatch = true;')
$endAnchor = 'if (!spriteDepthDecision.bindDepth) mainDSV = nullptr;'
$end = $source.IndexOf($endAnchor, [Math]::Max(0, $start))
if ($start -lt 0 -or $end -lt $start) { throw 'Production mismatch continuation block missing' }
$block = $source.Substring($start, $end + $endAnchor.Length - $start)
$draws = [regex]::Matches($source, '(?m)^\s*if \(spriteDepthDecision.drawSprites\) context->DrawInstanced\([^\r\n]+')
if ($draws.Count -ne 2) { throw 'Expected both production sprite submit gates' }
foreach ($draw in $draws) {
    if ($draw.Value -notmatch '^\s*if \(spriteDepthDecision\.drawSprites\) context->DrawInstanced\(4, instances, 0, 0\);\s*$') { throw 'Unexpected production sprite submit semantics' }
}
# Each unified count must still come from its own legacy sprite quota/group.
foreach ($count in @('quota','group.totalEntries')) {
    if ($source -notmatch ('(?m)^\s*uint32_t instances = ' + [regex]::Escape($count) + ';')) { throw "Production instance source missing: $count" }
}
$fixture = "void MismatchBlock() {`r`n$block`r`n++continued;`r`n}`r`nvoid SubmitSprites() {`r`n" + (($draws | ForEach-Object { $_.Value }) -join "`r`n") + "`r`n}`r`n"
# Execute the production lifecycle blocks, including their real GUI branch/age expression.
$drawStart = $source.IndexOf('void GPUParticles::Draw()')
$entryStart = $source.IndexOf('volumeVisibilityAttempt = {};', $drawStart)
$entryEnd = $source.IndexOf('// The panel''s visibility', $entryStart)
$cameraStart = $source.IndexOf('volumeVisibilityAttempt.mirror = volumeCameraMirrorValid;', $drawStart)
$cameraEnd = $source.IndexOf('perFrame.cameraView = lastPerFrame.cameraView;', $cameraStart)
$guiStart = $source.IndexOf('if (changed) volumeVisibilityAttempt = {};')
$guiEnd = $source.IndexOf('ImGui::TextUnformatted(T(TKEY("volume_test_tristate")', $guiStart)
if ($entryStart -lt 0 -or $entryEnd -le $entryStart -or $cameraStart -lt 0 -or $cameraEnd -le $cameraStart -or $guiStart -lt 0 -or $guiEnd -le $guiStart) { throw 'Production lifecycle extraction anchors missing' }
$entry = $source.Substring($entryStart, $entryEnd - $entryStart)
# End immediately after the real no-current/no-history return, before fallback copying.
$camera = $source.Substring($cameraStart, $cameraEnd - $cameraStart)
$gui = $source.Substring($guiStart, $guiEnd - $guiStart)
$fixture += "void DrawEntry() {`r`n$entry`r`n}`r`nvoid CameraEarlyExit(bool cameraResolvedThisFrame, bool volumeCameraMirrorValid, bool lastPerFrameValid) {`r`n$camera`r`n}`r`n++inverseVisits;`r`n}`r`nvoid PanelStep(bool changed) {`r`n$gui`r`n}`r`n}`r`n"
$fixturePath = "$build\volume_diagnostics_probe_under_test.h"
$encoding = New-Object Text.UTF8Encoding($false)
$vs = 'C:\Program Files\Microsoft Visual Studio\18\Community'
Import-Module (Join-Path $vs 'Common7\Tools\Microsoft.VisualStudio.DevShell.dll')
Enter-VsDevShell -VsInstallPath $vs -SkipAutomaticLocation -DevCmdArguments '-arch=x64 -host_arch=x64' | Out-Null
Push-Location $build
try {
    if ($CompileOnly) {
        [IO.File]::WriteAllText($fixturePath, $fixture, $encoding)
        & cl.exe /nologo /EHsc /std:c++20 /W4 /WX /I "$build" /I "$cs\src\Features" "$dir\volume_diagnostics_probe.cpp" /Fe:volume-diagnostics.exe
        if ($LASTEXITCODE -ne 0) { throw 'Volume diagnostics syntax fixture compilation failed (not behavior RED)' }
        Write-Output 'VOLUME_DIAGNOSTICS_COMPILE_ONLY=PASS (no behavior executed)'
        exit 0
    }
    # Negative control modifies only the generated build fixture, never production sources.
    $resetAt = $fixture.IndexOf('volumeVisibilityAttempt = {};')
    if ($resetAt -lt 0) { throw 'Draw reset missing from extracted fixture' }
    $mutated = $fixture.Remove($resetAt, 'volumeVisibilityAttempt = {};'.Length)
    [IO.File]::WriteAllText($fixturePath, $mutated, $encoding)
    & cl.exe /nologo /EHsc /std:c++20 /W4 /WX /I "$build" /I "$cs\src\Features" "$dir\volume_diagnostics_probe.cpp" /Fe:volume-diagnostics-negative.exe
    if ($LASTEXITCODE -ne 0) { throw 'Negative control fixture compilation failed (not a valid RED)' }
    $negativeOutput = & .\volume-diagnostics-negative.exe
    $negativeExit = $LASTEXITCODE
    $negativeOutput | Write-Output
    if ($negativeExit -eq 0 -or ($negativeOutput -join "`n") -notmatch 'Draw entry must clear previous Submitted') { throw 'Missing reset negative control did not fail the lifecycle assertion' }
    Write-Output 'RED confirmed: removed Draw reset rejected by executable lifecycle assertion'
    [IO.File]::WriteAllText($fixturePath, $fixture, $encoding)
    & cl.exe /nologo /EHsc /std:c++20 /W4 /WX /I "$build" /I "$cs\src\Features" "$dir\volume_diagnostics_probe.cpp" /Fe:volume-diagnostics.exe
    if ($LASTEXITCODE -ne 0) { throw 'Volume diagnostics production helper fixture compilation failed' }
    & .\volume-diagnostics.exe
    if ($LASTEXITCODE -ne 0) { throw 'Volume diagnostics behavior failed' }
} finally {
    [IO.File]::WriteAllText($fixturePath, $fixture, $encoding)
    Pop-Location
}
# Guard actual production wiring as well as executing the shared decision helper.
$source = [IO.File]::ReadAllText("$cs\src\Features\GPUParticles.cpp")
foreach ($anchor in @('DecideSpriteDepth(volumeVisibilityTests, true, hasVolumeRequests)', 'if (!spriteDepthDecision.continueDraw)', 'mainDSV = nullptr;', 'GPUParticlesVolume::VolumeCameraGate(volumeVisibilityTests, cameraResolvedThisFrame, volumeCameraMirrorValid,', 'GPUParticlesVolume::VolumeOcclusion(volumeVisibilityTests, EmitterOccluded(definition))', 'volumeVisibilityAttempt.inverseFinite = true;', 'volumeVisibilityAttempt.result = volumeRenderer.lastDrawResult;')) {
    if (!$source.Contains($anchor)) { throw "Production wiring missing: $anchor" }
}
Write-Output 'PASS: production Draw wiring'
exit 0
