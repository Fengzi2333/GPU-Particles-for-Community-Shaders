param([string]$Evidence = 'CommunityShaders\build\ALL\mesh-20261114\state01')
$ErrorActionPreference = 'Stop'
$dir = Split-Path -Parent $MyInvocation.MyCommand.Path
$root = (Resolve-Path (Join-Path $dir '..\..')).Path
if (-not [IO.Path]::IsPathRooted($Evidence)) { $Evidence = Join-Path $root $Evidence }
$Evidence = [IO.Path]::GetFullPath($Evidence)
if (-not $Evidence.StartsWith($root + '\', [StringComparison]::OrdinalIgnoreCase)) { throw 'Evidence must be inside workspace' }
if (Test-Path -LiteralPath $Evidence) { throw "Evidence run path already exists; choose a new run directory: $Evidence" }
New-Item -ItemType Directory -Path $Evidence -ErrorAction Stop | Out-Null
$utf8 = New-Object Text.UTF8Encoding($false)
function Run-Native([string]$Program, [string[]]$Arguments, [string]$Stem) {
    $p = Start-Process -FilePath $Program -ArgumentList $Arguments -WorkingDirectory $Evidence -NoNewWindow -Wait -PassThru -RedirectStandardOutput "$Evidence\$Stem.stdout.txt" -RedirectStandardError "$Evidence\$Stem.stderr.txt"
    [IO.File]::WriteAllText("$Evidence\$Stem.exit.txt", [string]$p.ExitCode, $utf8)
    Write-Host "$Stem EXIT=$($p.ExitCode)"
    return $p.ExitCode
}
$shaderRoot = Join-Path $root 'CommunityShaders\features\GPUParticles\Shaders'
$commonRoot = Join-Path $root 'CommunityShaders\package\Shaders'
$header = Join-Path $shaderRoot 'GPUParticles\MeshState.hlsli'
$source = [IO.File]::ReadAllText($header)
$snapshot = Join-Path $Evidence 'sources'
New-Item -ItemType Directory $snapshot | Out-Null
$inputs = @($header, (Join-Path $shaderRoot 'GPUParticles\CrossBillboard.hlsli'), (Join-Path $shaderRoot 'GPUParticles\GPUParticles.hlsli'), (Join-Path $commonRoot 'Common\Random.hlsli'), (Join-Path $dir 'mesh_state_probe.cpp'), (Join-Path $dir 'mesh_state_probe.hlsl'), $MyInvocation.MyCommand.Path)
foreach ($name in @('GPUParticlesMeshGpu.h','GPUParticlesMeshConfig.h','GPUParticlesCross.h','GPUParticlesMaterial.h','GPUParticlesMeshPaths.h')) { $inputs += Join-Path $root "CommunityShaders\src\Features\$name" }
foreach ($path in $inputs) { Copy-Item -LiteralPath $path -Destination $snapshot }
Get-ChildItem $snapshot -File | Get-FileHash -Algorithm SHA256 | Select-Object Path,Hash | Export-Csv "$Evidence\source_sha256.csv" -NoTypeInformation -Encoding UTF8
[IO.File]::WriteAllText("$Evidence\contract.txt", "Actual MeshBirthState/MeshSimulateState/MeshFinalOrientation/MeshStateIndex and Cross math execute as cs_5_0 on D3D11 WARP. CPU uses actual 48B State/192B EmitterGpu and actual BuildEmitterGpu, with independent double quaternion/PCG oracle. Fixed abs tolerance 3e-4, quaternion sign invariant; layout echo exact bits.`nFrame orientation is prepared by fixture for World/Emitter before birth and Live updates: this is NOT proof of main Emit/Sim integration or engine-node capture. Stale slot overwrite/death/rebirth are explicit helper calls in the test kernel, not production scheduling evidence.`nPublication scope: independent expectedBirthPublication/expectedNextPublication fixture inputs verify all four uint lanes, nonzero resource64, admission invalidation, per-lane stale publication rejection at birth and simulation, and negative/nonfinite simulation dt. Negative birth presimulation offset remains legal. CPU integration must pair complete main generation64 with complete Mesh resource generation64; GPU mainToken32 is only extra coherence, not standalone identity. This compute test does NOT prove CPU generation pairing or main Emit/Sim publication.`n", $utf8)
$vs = 'C:\Program Files\Microsoft Visual Studio\18\Community'
Import-Module (Join-Path $vs 'Common7\Tools\Microsoft.VisualStudio.DevShell.dll')
Enter-VsDevShell -VsInstallPath $vs -SkipAutomaticLocation -DevCmdArguments '-arch=x64 -host_arch=x64' | Out-Null
$cl = (Get-Command cl.exe).Source
$fxc = 'C:\Program Files (x86)\Windows Kits\10\bin\10.0.26100.0\x64\fxc.exe'
$productionCode = -1
$negativeCodes = @{}
try {
    $code = Run-Native $cl @('/nologo','/EHsc','/std:c++20','/O2','/fp:precise',('"'+$dir+'\mesh_state_probe.cpp"'),('/Fe:"'+$Evidence+'\mesh_state_probe.exe"'),'/link','d3d11.lib') 'host_compile'
    if ($code -ne 0) { throw 'Host compilation failed; original logs retained' }
    foreach ($variant in @('production','negative_ignore_Z_angular','negative_ignore_publication')) {
        $include = $shaderRoot
        if ($variant -ne 'production') {
            $include = Join-Path $Evidence $variant
            New-Item -ItemType Directory -Path "$include\GPUParticles" | Out-Null
            if ($variant -eq 'negative_ignore_Z_angular') {
                $mutant = $source.Replace('state.angularVelocity.z = lerp(config.angularVelocityMin.z, config.angularVelocityMax.z, GPUParticles_Rand(rotationSeed));', 'state.angularVelocity.z = 0;')
            } else {
                $mutant = $source.Replace('return config.mode.w == 1 && any(expectedPublication.xy != 0) && all(config.publication == expectedPublication);', 'return config.mode.w == 1;')
            }
            if ($source -eq $mutant) { throw 'Negative mutation anchor missing' }
            [IO.File]::WriteAllText("$include\GPUParticles\MeshState.hlsli", $mutant, $utf8)
        }
        $code = Run-Native $fxc @('/nologo','/T','cs_5_0','/E','main','/Gis','/Vi','/I',('"'+$include+'"'),'/I',('"'+$shaderRoot+'"'),'/I',('"'+$commonRoot+'"'),'/Fo',('"'+$Evidence+'\'+$variant+'.bin"'),('"'+$dir+'\mesh_state_probe.hlsl"')) "$variant`_compile"
        if ($code -ne 0) { throw "$variant shader compilation failed; original logs retained" }
        $code = Run-Native "$Evidence\mesh_state_probe.exe" @(('"'+$Evidence+'\'+$variant+'.bin"'),('"'+$Evidence+'\'+$variant+'"')) "$variant`_run"
        if ($variant -eq 'production') { $productionCode = $code } else { $negativeCodes[$variant] = $code }
    }
} finally {
    Get-ChildItem $Evidence -Recurse -File | Where-Object { $_.Name -ne 'artifact_sha256.csv' } | Get-FileHash -Algorithm SHA256 | Select-Object Path,Hash | Export-Csv "$Evidence\artifact_sha256.csv" -NoTypeInformation -Encoding UTF8
}
if ($productionCode -ne 0) { throw "Production numerical assertions failed (exit=$productionCode); original logs and raw values retained" }
foreach ($variant in @('negative_ignore_Z_angular','negative_ignore_publication')) {
    if ($negativeCodes[$variant] -ne 2) { throw "Compiled $variant was not rejected by numerical assertions (exit=$($negativeCodes[$variant]))" }
}
Write-Host 'MESH_STATE_PROBE=PASS; actual WARP state helpers match CPU; both compiled negative controls rejected.'
