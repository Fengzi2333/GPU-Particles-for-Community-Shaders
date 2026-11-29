param([string]$Evidence = 'CommunityShaders\build\ALL\mesh-20261114\pbr01')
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
$vs = 'C:\Program Files\Microsoft Visual Studio\18\Community'
Import-Module (Join-Path $vs 'Common7\Tools\Microsoft.VisualStudio.DevShell.dll')
Enter-VsDevShell -VsInstallPath $vs -SkipAutomaticLocation -DevCmdArguments '-arch=x64 -host_arch=x64' | Out-Null
$cl = (Get-Command cl.exe).Source
$fxc = 'C:\Program Files (x86)\Windows Kits\10\bin\10.0.26100.0\x64\fxc.exe'
$shaderRoot = Join-Path $root 'CommunityShaders\package\Shaders'
$helper = Join-Path $shaderRoot 'Common\SurfaceMetallicRoughness.hlsli'
$source = [IO.File]::ReadAllText($helper)
$inputs = @((Join-Path $dir 'mesh_pbr_probe.cpp'), (Join-Path $dir 'mesh_pbr_probe.hlsl'), $MyInvocation.MyCommand.Path)
# Hash the actual CS include closure conservatively (all Common headers); retain
# immutable input snapshots so later edits cannot change the meaning of evidence.
$snapshot = Join-Path $Evidence 'sources'
New-Item -ItemType Directory -Force $snapshot | Out-Null
Copy-Item (Join-Path $shaderRoot 'Common') $snapshot -Recurse -Force
foreach ($path in $inputs) { Copy-Item $path $snapshot -Force }
Get-ChildItem $snapshot -Recurse -File | Get-FileHash -Algorithm SHA256 | Select-Object Path,Hash | Export-Csv "$Evidence\source_sha256.csv" -NoTypeInformation -Encoding UTF8
[IO.File]::WriteAllText("$Evidence\contract.txt", "Defaults: metallic=0 roughness=.5 AO=1 dielectricF0=.04 normalStrength=1; channel selection and normal-map decode owned by caller.`nEvaluation uses CS PBR working color, not VanillaNormalization. FromTraditionalLight requires actual b6 LL state: LL=1 compensation1; LL=0 compensationPI. No repeated compensation for PBR-context light. BaseColor must match PBR material working reflectance: LL on decoded linear; LL off LinearToSrgb(decodedLinear), equivalent to native TRUE_PBR Color::Diffuse without enabling that define. F0/scalars remain data. Final PBRLightingScale belongs to main PS; IrradianceToLinear converts diffuse before adding specular, never the combined lobes. Texture decode/tint and final PS conversion are not covered by this compute probe.`nCPU reference: independent double arithmetic matching default CS GGX/Fresnel/Smith/EnvBRDF/AO; abs2e-5 rel5e-4, min-rough direct spec rel1e-2 due float cancellation. No renderer or game validation claimed.`n", $utf8)
$code = Run-Native $cl @('/nologo','/EHsc','/std:c++20','/O2','/fp:precise',('"'+$dir+'\mesh_pbr_probe.cpp"'),('/Fe:"'+$Evidence+'\mesh_pbr_probe.exe"'),'/link','d3d11.lib','d3dcompiler.lib') 'host_compile'
if ($code -ne 0) { throw 'Host compilation failed; see raw logs' }
$variants = @('production','negative_visibility_squared','negative_metal_diffuse')
foreach ($variant in $variants) {
    $include = $shaderRoot
    if ($variant -ne 'production') {
        $include = Join-Path $Evidence $variant
        New-Item -ItemType Directory -Force "$include\Common" | Out-Null
        $mutant = $source
        if ($variant -eq 'negative_visibility_squared') {
            $mutant = $mutant.Replace('pbrLightColor * saturate(visibility) * NdotL', 'pbrLightColor * saturate(visibility) * saturate(visibility) * NdotL')
        } else {
            $mutant = $mutant.Replace('material.baseColor * (1 - metallic)', 'material.baseColor')
        }
        if ($mutant -eq $source) { throw 'Mutation anchor missing' }
        [IO.File]::WriteAllText("$include\Common\SurfaceMetallicRoughness.hlsli", $mutant, $utf8)
    }
    $code = Run-Native $fxc @('/nologo','/T','cs_5_0','/E','main','/Gis','/Vi','/I',('"'+$include+'"'),'/I',('"'+$shaderRoot+'"'),'/Fo',('"'+$Evidence+'\'+$variant+'.bin"'),('"'+$dir+'\mesh_pbr_probe.hlsl"')) "$variant`_compile"
    if ($code -ne 0) { throw "$variant shader compile failed" }
    $code = Run-Native "$Evidence\mesh_pbr_probe.exe" @(('"'+$Evidence+'\'+$variant+'.bin"'),('"'+$Evidence+'\'+$variant+'"')) "$variant`_run"
    if ($variant -eq 'production' -and $code -ne 0) { throw 'Production numerical assertions failed' }
    if ($variant -ne 'production' -and $code -ne 2) { throw "Negative control was not rejected by numerical assertions: $variant" }
}
Get-ChildItem $Evidence -Recurse -File | Where-Object { $_.Name -ne 'artifact_sha256.csv' } | Get-FileHash -Algorithm SHA256 | Select-Object Path,Hash | Export-Csv "$Evidence\artifact_sha256.csv" -NoTypeInformation -Encoding UTF8
Write-Host 'MESH_PBR_PROBE=PASS; production WARP numbers match CPU; both compiled negative controls rejected.'
