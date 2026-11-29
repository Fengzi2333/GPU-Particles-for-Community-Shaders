param(
    [ValidatePattern('^[A-Za-z0-9][A-Za-z0-9_-]*$')]
    [string]$Run = (Get-Date -Format 'yyyyMMdd-HHmmss-fff'),
    [string]$DependencyInclude,
    [switch]$CheckCrossVsFailure,
    [string]$RibbonBaselineShader
)
$ErrorActionPreference = 'Stop'
$cs = (Resolve-Path (Join-Path $PSScriptRoot '..\..\CommunityShaders')).Path
$out = Join-Path $cs "build\ALL\l4-universal\regression\$Run"
if (Test-Path -LiteralPath $out) { throw "Run already exists: $out" }
if ($RibbonBaselineShader) { $RibbonBaselineShader = (Resolve-Path -LiteralPath $RibbonBaselineShader).Path }
if (!$DependencyInclude) {
    $DependencyInclude = Join-Path $cs 'build\ALL\vcpkg_installed\x64-windows-static-md-release\include'
}
$DependencyInclude = (Resolve-Path -LiteralPath $DependencyInclude).Path
if (!(Test-Path -LiteralPath "$DependencyInclude\nlohmann\json.hpp")) {
    throw 'Configure the ALL preset first or pass -DependencyInclude pointing to its vcpkg headers.'
}
$vs = 'C:\Program Files\Microsoft Visual Studio\18\Community'
Import-Module "$vs\Common7\Tools\Microsoft.VisualStudio.DevShell.dll"
Enter-VsDevShell -VsInstallPath $vs -SkipAutomaticLocation -DevCmdArguments '-arch=x64 -host_arch=x64' | Out-Null

# Standalone WARP host: use the same runtime entry, include resolver, stage defines and
# creation dispatch as CS. Only engine singletons/logging are supplied by the probe.
function Export-SourceSection([string]$File, [string]$Start, [string]$End) {
    $text = [IO.File]::ReadAllText($File)
    $begin = $text.IndexOf($Start, [StringComparison]::Ordinal)
    if ($begin -lt 0) { throw "Missing compiler extraction start '$Start' in $File" }
    $finish = $text.IndexOf($End, $begin + $Start.Length, [StringComparison]::Ordinal)
    if ($finish -lt 0) { throw "Missing compiler extraction end '$End' in $File" }
    $text.Substring($begin, $finish - $begin)
}
$shaders = Join-Path $out 'Data\Shaders'
New-Item -ItemType Directory -Path $shaders -Force | Out-Null
$d3d = Export-SourceSection "$cs\src\Utils\D3D.cpp" 'GUID WKPDID_D3DDebugObjectNameT' '// RAII wrapper for D3D mapped resources'
$defines = Export-SourceSection "$cs\src\Utils\Format.cpp" 'std::string DefinesToString(const std::vector<D3D_SHADER_MACRO>& defines)' 'std::string FixFilePath('
$wstring = Export-SourceSection "$cs\src\Utils\Format.cpp" 'std::string WStringToString(' 'std::string FormatMilliseconds('
[IO.File]::WriteAllText("$out\production_shader_compiler.inc", "$defines`n$wstring`n$d3d", (New-Object Text.UTF8Encoding($false)))
Copy-Item "$cs\features\GPUParticles\Shaders\GPUParticles" "$shaders\GPUParticles" -Recurse
Copy-Item "$cs\package\Shaders\Common" "$shaders\Common" -Recurse
Copy-Item "$PSScriptRoot\transmittance_universal_query_fixture.hlsl" "$shaders\universal-query.hlsl"

$utf8 = New-Object Text.UTF8Encoding($false)
Push-Location $out
try {
    & cl.exe /nologo /EHsc /std:c++latest /W4 /WX /O2 /MD /I "$out" /I "$cs\src" /I "$cs\src\Features" /external:I "$DependencyInclude" /external:W0 "$PSScriptRoot\transmittance_universal_probe.cpp" /Fe:transmittance-universal.exe /Fo:transmittance-universal.obj /link d3d11.lib d3dcompiler.lib windowsapp.lib | Tee-Object -Variable compileOutput
    $compileExit = $LASTEXITCODE
    [IO.File]::WriteAllLines("$out\compile.log", [string[]]$compileOutput, $utf8)
    if ($compileExit -ne 0) { throw "Universal regression C++ compile failed: $out\compile.log" }
    Write-Output 'L4_UNIVERSAL_HOST_COMPILE_EXIT=0'
    & "$out\transmittance-universal.exe" | Tee-Object -Variable probeOutput
    $probeExit = $LASTEXITCODE
    [IO.File]::WriteAllLines("$out\execution.log", [string[]]$probeOutput, $utf8)
    if ($probeExit -ne 0) { throw "Universal WARP regression failed: $out\execution.log" }

    function New-PrivateShaderRun([string]$Name) {
        $private = Join-Path $out $Name
        New-Item -ItemType Directory -Path $private | Out-Null
        Copy-Item -LiteralPath "$out\Data" -Destination "$private\Data" -Recurse
        $private
    }
    function Invoke-PrivateShaderRun([string]$Private, [string[]]$Arguments = @()) {
        Push-Location $Private
        try {
            & "$out\transmittance-universal.exe" @Arguments | Tee-Object -Variable output | Out-Host
            $exitCode = $LASTEXITCODE
            [IO.File]::WriteAllLines("$Private\execution.log", [string[]]$output, $utf8)
            @{ Exit = $exitCode; Log = ($output -join "`n") }
        } finally { Pop-Location }
    }
    if ($CheckCrossVsFailure) {
        $private = New-PrivateShaderRun 'cross-vs-failure'
        $vsPath = "$private\Data\Shaders\GPUParticles\TransmittanceSurfaceVS.hlsl"
        $injection = "#ifdef GPUPARTICLES_CROSS_BILLBOARD`r`n#error L4_TEST_CROSS_VS_ONLY`r`n#endif`r`n"
        [IO.File]::WriteAllText($vsPath, $injection + [IO.File]::ReadAllText($vsPath), $utf8)
        $result = Invoke-PrivateShaderRun $private @('--cross-vs-failure')
        if ($result.Exit -ne 0 -or $result.Log -notmatch 'error.*L4_TEST_CROSS_VS_ONLY' -or
            $result.Log -notmatch 'L4_UNIVERSAL_CROSS_VS_FAILURE=PASS' -or
            [regex]::Matches($result.Log, '(?m)^Compiling .*TransmittanceSurfaceVS\.hlsl with GPUPARTICLES_CROSS_BILLBOARD=1').Count -ne 1) {
            throw "Cross-only compile failure was not isolated and latched: $private\execution.log"
        }
    }
    if ($RibbonBaselineShader) {
        $private = New-PrivateShaderRun 'ribbon-baseline-red'
        Copy-Item -LiteralPath $RibbonBaselineShader -Destination "$private\Data\Shaders\GPUParticles\RibbonRender.hlsli" -Force
        $result = Invoke-PrivateShaderRun $private
        if ($result.Exit -ne 1 -or $result.Log -notmatch 'FAIL: ParticleChain ColorDriver=Length .*footprint ray') {
            throw "Original Ribbon shader did not fail the expected numeric assertion: $private\execution.log"
        }
        Write-Output 'L4_UNIVERSAL_RIBBON_BASELINE_RED=PASS'
    }
    Write-Output "Artifacts: $out"
} finally {
    Pop-Location
}
# The private baseline intentionally exits 1; all designated outcomes matched.
exit 0
