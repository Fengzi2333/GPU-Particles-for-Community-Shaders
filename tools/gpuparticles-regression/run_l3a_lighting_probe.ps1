param([switch]$CpuOnly, [switch]$SkipFaultInjection)
$ErrorActionPreference = 'Stop'
$dir = Split-Path -Parent $MyInvocation.MyCommand.Path
$root = (Resolve-Path (Join-Path $dir '..\..')).Path
$cs = Join-Path $root 'CommunityShaders'
. "$dir\legacy_regression_paths.ps1"
$build = Resolve-LegacyRegressionBuildDirectory (Join-Path $cs 'build\ALL\l3a-regression')
if ($env:GPUPARTICLES_LEGACY_OUTPUT_ROOT) { $SkipFaultInjection = $true; Write-Output 'SKIPPED_PRODUCTION_FAULT_INJECTION=l3a-lighting (isolated mode; positive suite retained)' }
New-Item -ItemType Directory -Path $build -Force | Out-Null
$vs = 'C:\Program Files\Microsoft Visual Studio\18\Community'
Import-Module (Join-Path $vs 'Common7\Tools\Microsoft.VisualStudio.DevShell.dll')
Enter-VsDevShell -VsInstallPath $vs -SkipAutomaticLocation -DevCmdArguments '-arch=x64 -host_arch=x64' | Out-Null
$fxc = 'C:\Program Files (x86)\Windows Kits\10\bin\10.0.26100.0\x64\fxc.exe'
if (-not $CpuOnly) {
& $fxc /nologo /T cs_5_0 /E main /D COMPUTESHADER /D IBL /D IBL_DEFERRED /D SKYLIGHTING /D SKYLIGHTING_PROBE_REGISTER=t8 /I "$cs\features\GPUParticles\Shaders" /I "$cs\features\IBL\Shaders" /I "$cs\package\Shaders" /I "$cs\build\ALL\aio\Shaders" /Fo "$build\l3a_lighting.bin" "$dir\l3a_lighting_probe.hlsl"
if ($LASTEXITCODE -ne 0) { throw "fxc failed: $LASTEXITCODE" }
& $fxc /nologo /T cs_5_0 /E main /D COMPUTESHADER /D IBL /D IBL_DEFERRED /I "$cs\features\GPUParticles\Shaders" /I "$cs\features\IBL\Shaders" /I "$cs\package\Shaders" /I "$cs\build\ALL\aio\Shaders" /Fo "$build\l3a_lighting_nosky.bin" "$dir\l3a_lighting_probe.hlsl"
if ($LASTEXITCODE -ne 0) { throw "no-skylighting fxc failed: $LASTEXITCODE" }
}
# Compile the exact dependency-free producer decision from the production header.
# Extraction avoids pulling Skyrim/Feature/D3D wrappers into the standalone CPU test.
$header = [IO.File]::ReadAllText((Join-Path $cs 'src\Features\IBL.h'))
$contract = [regex]::Match($header, '(?s)struct IBLDiffuseAvailability\s*\{.*?\r?\n\};').Value
if (-not $contract) { throw 'production IBL availability contract not found' }
$sourceHeader = [IO.File]::ReadAllText((Join-Path $cs 'src\Features\DynamicCubemaps.h'))
$sourceContract = [regex]::Match($sourceHeader, '(?s)struct DynamicCubemapSourceEpoch\s*\{.*?\r?\n\};').Value
if (-not $sourceContract) { throw 'production cubemap source epoch contract not found' }
[IO.File]::WriteAllText((Join-Path $build 'l3a_availability_contract.h'), ('#include "DynamicCubemapSpecularPublication.h"' + "`n" + $sourceContract + "`n" + $contract), (New-Object Text.UTF8Encoding($false)))
Push-Location $build
try {
    & cl.exe /nologo /EHsc /std:c++latest /O2 /I "$build" /I "$cs\src\Features" "$dir\l3a_availability_probe.cpp" /Fe:"$build\l3a_availability.exe"
    if ($LASTEXITCODE -ne 0) { throw "availability cl failed: $LASTEXITCODE" }
    & "$build\l3a_availability.exe"
    if ($LASTEXITCODE -ne 0) { throw "availability behavior failed: $LASTEXITCODE" }
    if (-not $CpuOnly) {
    & cl.exe /nologo /EHsc /std:c++17 /O2 "$dir\l3a_lighting_probe.cpp" /Fe:"$build\l3a_lighting.exe" /link d3d11.lib d3dcompiler.lib
    if ($LASTEXITCODE -ne 0) { throw "cl failed: $LASTEXITCODE" }
    & "$build\l3a_lighting.exe" "$build\l3a_lighting.bin"
    if ($LASTEXITCODE -ne 0) { throw "L3a behavior failed: $LASTEXITCODE" }
    & "$build\l3a_lighting.exe" "$build\l3a_lighting_nosky.bin" 'nosky'
    if ($LASTEXITCODE -ne 0) { throw "L3a no-skylighting behavior failed: $LASTEXITCODE" }
    }
} finally { Pop-Location }

# Serial-only source mutation: compile the real includes, never a copied formula.
if (-not $CpuOnly -and -not $SkipFaultInjection) {
    function Assert-L3aNumericalMutation([int]$Code, [string[]]$Output) {
        $summary = @($Output | Where-Object { $_ -cmatch '^L3A_CASES=84 L3A_FAILED=([1-9][0-9]*)$' })
        if ($Code -ne 1 -or $summary.Count -ne 1 -or $Output -match '^ERROR:') {
            throw "L3a mutation infrastructure failure: exit=$Code; output=$($Output -join '; ')"
        }
        Write-Host "L3A_NUMERICAL_SUMMARY=$($summary[0]); exit=$Code"
    }
    $missing = Join-Path $build ([guid]::NewGuid().ToString() + '.missing.bin')
    $controlOutput = @(& "$build\l3a_lighting.exe" $missing)
    $controlExit = $LASTEXITCODE
    $controlOutput | Write-Host
    foreach ($control in @(
        @{ Code=$controlExit; Output=$controlOutput },
        @{ Code=1; Output=@('ERROR: controlled host failure') },
        @{ Code=1; Output=@('L3A_CASES=84 L3A_FAILED=0') })) {
        $rejected = $false
        try { Assert-L3aNumericalMutation $control.Code $control.Output } catch { $rejected = $true }
        if (-not $rejected) { throw 'L3a gate accepted a non-numerical control' }
        Write-Host "L3A_GATE_CONTROL_REJECTED_EXIT=$($control.Code)"
    }
    $shaderDir = Join-Path $cs 'features\GPUParticles\Shaders\GPUParticles'
    $faults = @(
        @{ Module='ParticleAmbientLighting.hlsli'; Name='IBL visibility applied twice';
           Find="`t`t// IBL has already applied its mode-specific visibility once.`r`n`t`ta_probeVisibility = 1.0f;";
           Replace="`t`t// Fault: leave probe attenuation after IBL.`r`n" },
        @{ Module='ParticleLightingComposition.hlsli'; Name='directional shadow attenuates ambient';
           Find='return a_terms.ambient * a_terms.probeVisibility';
           Replace='return a_terms.ambient * a_terms.probeVisibility * GPUParticles_ShadowFactor(a_terms)' },
        @{ Module='ParticleLightingComposition.hlsli'; Name='material alpha changes';
           Find='return a_material;'; Replace='a_material.a *= factor.x; return a_material;' }
    )
    foreach ($fault in $faults) {
        $path = Join-Path $shaderDir $fault.Module
        $bytes = [IO.File]::ReadAllBytes($path)
        $hash = (Get-FileHash $path -Algorithm SHA256).Hash
        try {
            $text = [Text.Encoding]::UTF8.GetString($bytes)
            $newline = if ($text.Contains("`r`n")) { "`r`n" } else { "`n" }
            $find = $fault.Find.Replace("`r`n", "`n").Replace("`n", $newline)
            $replace = $fault.Replace.Replace("`r`n", "`n").Replace("`n", $newline)
            if (-not $text.Contains($find)) { throw "fault target not found: $($fault.Name) in $path" }
            [IO.File]::WriteAllText($path, $text.Replace($find, $replace), (New-Object Text.UTF8Encoding($false)))
            $bin = Join-Path $build 'l3a_lighting_fault.bin'
            & $fxc /nologo /T cs_5_0 /E main /D COMPUTESHADER /D IBL /D IBL_DEFERRED /D SKYLIGHTING /D SKYLIGHTING_PROBE_REGISTER=t8 /I "$cs\features\GPUParticles\Shaders" /I "$cs\features\IBL\Shaders" /I "$cs\package\Shaders" /I "$cs\build\ALL\aio\Shaders" /Fo $bin "$dir\l3a_lighting_probe.hlsl"
            if ($LASTEXITCODE -ne 0) { throw "fault shader did not compile: $($fault.Name)" }
            $faultOutput = @(& "$build\l3a_lighting.exe" $bin)
            $faultExit = $LASTEXITCODE
            $faultOutput | Write-Host
            Assert-L3aNumericalMutation $faultExit $faultOutput
            Write-Host "L3A_MUTATION_CAUGHT=$($fault.Name)"
        } finally {
            [IO.File]::WriteAllBytes($path, $bytes)
            if ((Get-FileHash $path -Algorithm SHA256).Hash -ne $hash) { throw "module not restored: $path" }
            Write-Host "L3A_RESTORED_SHA256=$hash"
        }
    }
}
exit 0
