param([switch]$ShadersOnly, [switch]$CompareBefore, [switch]$WarpOnly, [switch]$Motion,
    [ValidatePattern('\A[A-Za-z0-9_-]+\z')][string]$Label = (Get-Date -Format 'yyyyMMdd-HHmmss-fff'),
    [ValidatePattern('\A[A-Za-z0-9_-]+\z')][string]$FromShaderRun)
if ($FromShaderRun -and ($WarpOnly -or $CompareBefore)) { throw 'FromShaderRun requires fresh fixture compilation and does not run CompareBefore' }
$ErrorActionPreference = 'Stop'
$cs = (Resolve-Path (Join-Path $PSScriptRoot '..\..\CommunityShaders')).Path
$evidenceRoot = Join-Path $cs 'build\ALL\gp-reuse-fog'
$out = Join-Path $evidenceRoot $Label
if (!$WarpOnly) {
    if (Test-Path -LiteralPath $out) { throw "New evidence label required: $out" }
    New-Item -ItemType Directory -Path $out | Out-Null
} elseif (!(Test-Path -LiteralPath $out)) { throw "Missing shader evidence: $out" }
Write-Host "PARTICLE_SCENE_FOG_EVIDENCE=$out"
$sdk = 'C:\Program Files (x86)\Windows Kits\10\bin\10.0.26100.0'
$fxc = Join-Path $sdk 'x64\fxc.exe'
$gp = Join-Path $cs 'features\GPUParticles\Shaders\GPUParticles'
$includes = @('/I', "$cs\package\Shaders")
foreach ($feature in 'GPUParticles','Exponential Height Fog','Dynamic Cubemaps','IBL','Skylighting','Light Limit Fix','Inverse Square Lighting','Volumetric Shadows') {
    $includes += @('/I', "$cs\features\$feature\Shaders")
}
$compiles = 0
$identical = 0
function Compile([string]$source, [string]$name, [string]$stage, [string[]]$defines) {
    $argsList = @('/nologo','/T',$stage,'/E','main','/O3','/Fo',"$out\$name.bin") + $includes
    foreach ($define in $defines) { if ($define) { $argsList += @('/D',$define) } }
    & $fxc @argsList $source
    if ($LASTEXITCODE -ne 0) { throw "$name shader exit=$LASTEXITCODE" }
    ++$script:compiles
}
function CompilePixel([string]$file, [string]$name, [string[]]$defines) {
    $ps = @('PSHADER') + $defines
    Compile "$gp\$file" $name 'ps_5_0' $ps
    Compile "$gp\$file" "$name-scene" 'ps_5_0' ($ps + 'GPUPARTICLES_SCENE_VOLUMETRIC_FOG=1')
    if ($CompareBefore -and $file -ne 'MeshOpaquePS.hlsl') {
        Compile "$evidenceRoot\before\$file" "$name-before" 'ps_5_0' $ps
        $hash = (Get-FileHash "$out\$name.bin").Hash
        if ($hash -ne (Get-FileHash "$out\$name-before.bin").Hash) { throw "$name opt-out DXBC changed" }
        ++$script:identical
    }
}
if (!$WarpOnly) {
    $pixels = @('sprite','sprite-scene','ribbon-scene','mesh-scene','mesh-ribbon-lit-scene','volume','volume-scene','opaque-scene')
    if ($Motion) { $pixels += @('sprite-motion','ribbon-motion','mesh-motion','mixed-motion','volume-motion') }
    if ($FromShaderRun) {
        # Preserve the original evidence. Copy exactly the PS blobs needed by the WARP host.
        $prior = Join-Path $evidenceRoot $FromShaderRun
        foreach ($name in $pixels) {
            $input = Get-FileHash -Algorithm SHA256 -LiteralPath "$prior\$name.bin"
            [IO.File]::Copy($input.Path, "$out\$name.bin")
            if ($input.Hash -ne (Get-FileHash -Algorithm SHA256 -LiteralPath "$out\$name.bin").Hash) { throw "PS bytecode changed: $name" }
        }
        Write-Host "PARTICLE_SCENE_FOG_REUSE_PS=$($pixels.Count) FROM=$prior"
    } else {
        $lighting = @('IBL=1','SSGI=1','SKYLIGHTING=1','VOLUMETRIC_SHADOWS=1')
        CompilePixel RenderPS.hlsl sprite
        CompilePixel RenderPS.hlsl sprite-clip @('GPUPARTICLES_CLIP_PROBE=1')
        CompilePixel RenderPS.hlsl sprite-lit $lighting
        CompilePixel RenderPS.hlsl ribbon @('GPUPARTICLES_RIBBON_RENDER=1')
        CompilePixel RenderPS.hlsl ribbon-lit-clip ($lighting + @('GPUPARTICLES_RIBBON_RENDER=1','GPUPARTICLES_CLIP_PROBE=1'))
        CompilePixel MeshRenderPS.hlsl mesh
        CompilePixel MeshRenderPS.hlsl mesh-lit ($lighting + @('DYNAMIC_CUBEMAPS=1','INVERSE_SQUARE_LIGHTING=1'))
        CompilePixel MeshRenderPS.hlsl mesh-ribbon-lit ($lighting + @('DYNAMIC_CUBEMAPS=1','GPUPARTICLES_RIBBON_RENDER=1'))
        CompilePixel MeshOpaquePS.hlsl opaque ($lighting + 'DYNAMIC_CUBEMAPS=1')
        CompilePixel VolumePS.hlsl volume
        CompilePixel VolumePS.hlsl volume-lit $lighting
        if ($Motion) {
            $motionDefines = @('PSHADER','WINPC','DX11','GPUPARTICLES_SCENE_VOLUMETRIC_FOG=1','GPUPARTICLES_TRANSPARENT_MOTION=1')
            Compile "$gp\RenderPS.hlsl" 'sprite-motion' 'ps_5_0' $motionDefines
            Compile "$gp\RenderPS.hlsl" 'ribbon-motion' 'ps_5_0' ($motionDefines + 'GPUPARTICLES_RIBBON_RENDER=1')
            Compile "$gp\MeshRenderPS.hlsl" 'mesh-motion' 'ps_5_0' $motionDefines
            Compile "$gp\MeshRenderPS.hlsl" 'mixed-motion' 'ps_5_0' ($motionDefines + $lighting + @('DYNAMIC_CUBEMAPS=1','INVERSE_SQUARE_LIGHTING=1','GPUPARTICLES_RIBBON_RENDER=1'))
            Compile "$gp\VolumePS.hlsl" 'volume-motion' 'ps_5_0' $motionDefines
        }
    }
    Get-FileHash -Algorithm SHA256 -LiteralPath @($pixels | ForEach-Object { "$out\$_.bin" }) |
        Select-Object Path,Hash | Export-Csv -LiteralPath "$out\pixels.sha256.csv" -NoTypeInformation -Encoding UTF8
    $renderVertex = [IO.File]::ReadAllText("$gp\RenderVS.hlsl")
    $signature = [regex]::Matches($renderVertex, '(?ms)^struct VSOutput\s*\{.*?^\};')
    if ($signature.Count -ne 1) { throw 'Cannot extract the unique production Sprite VSOutput' }
    [IO.File]::WriteAllText("$out\sprite_output.hlsli", $signature[0].Value)
    $includes += @('/I', $out)
    Compile "$PSScriptRoot\particle_scene_fog_fixture.hlsl" 'surface-vs' 'vs_5_0'
    Compile "$PSScriptRoot\particle_scene_fog_fixture.hlsl" 'surface-ribbon-vs' 'vs_5_0' @('GPUPARTICLES_RIBBON_RENDER=1')
    Compile "$PSScriptRoot\particle_scene_fog_fixture.hlsl" 'sprite-vs' 'vs_5_0' @('GPUPARTICLES_FIXTURE_SPRITE=1')
    Compile "$PSScriptRoot\particle_scene_fog_fixture.hlsl" 'sprite-ribbon-vs' 'vs_5_0' @('GPUPARTICLES_FIXTURE_SPRITE=1','GPUPARTICLES_RIBBON_RENDER=1')
    Compile "$gp\VolumeVS.hlsl" 'volume-vs' 'vs_5_0'
    Write-Host "PARTICLE_SCENE_FOG_FXC=PASS compiles=$compiles opt_out_dxbc_identical=$identical"
}
if ($ShadersOnly) { exit 0 }

# Extract and compile the actual accessor and bind methods against the WARP fixture.
# Engine frame/camera state is supplied by the host; never start the game.
$cpp = [IO.File]::ReadAllText("$cs\src\Features\ExponentialHeightFog.cpp")
$begin = $cpp.IndexOf('void ExponentialHeightFog::BindIntegratedLightScatteringForMainView(')
$end = $cpp.IndexOf('ID3D11ComputeShader* ExponentialHeightFog::GetMaterialSetupCS()')
if ($begin -lt 0 -or $end -le $begin) { throw 'EHF borrow method extraction changed' }
[IO.File]::WriteAllText("$out\fog_accessor.inc", $cpp.Substring($begin, $end - $begin))
$vs = 'C:\Program Files\Microsoft Visual Studio\18\Community'
Import-Module (Join-Path $vs 'Common7\Tools\Microsoft.VisualStudio.DevShell.dll')
Enter-VsDevShell -VsInstallPath $vs -SkipAutomaticLocation -DevCmdArguments '-arch=x64 -host_arch=x64' | Out-Null
Push-Location $out
try {
    & cl.exe /nologo /EHsc /std:c++20 /W4 /WX /I $out /I "$cs\src\Features" "$PSScriptRoot\particle_scene_fog_probe.cpp" /Fe:particle-scene-fog.exe /link d3d11.lib d3dcompiler.lib dxguid.lib
    if ($LASTEXITCODE -ne 0) { throw "WARP fixture build exit=$LASTEXITCODE" }
    $options = @()
    if ($Motion) { $options += '--motion' }
    & .\particle-scene-fog.exe @options
    if ($LASTEXITCODE -ne 0) { throw "WARP fixture exit=$LASTEXITCODE" }
} finally { Pop-Location }
