param([ValidatePattern('^[a-zA-Z0-9_-]+$')][string]$Label = 'regression')
$ErrorActionPreference = 'Stop'
$cs = (Resolve-Path "$PSScriptRoot\..\..\CommunityShaders").Path
$out = Join-Path $cs "build\ALL\mesh-emission\$Label"
$particles = Join-Path $cs 'features\GPUParticles\Shaders'
$pkgShaders = Join-Path $cs 'package\Shaders'
$srcFeat = Join-Path $cs 'src\Features'
$fxc = 'C:\Program Files (x86)\Windows Kits\10\bin\10.0.26100.0\x64\fxc.exe'
$vs = 'C:\Program Files\Microsoft Visual Studio\18\Community'
Import-Module "$vs\Common7\Tools\Microsoft.VisualStudio.DevShell.dll"
Enter-VsDevShell -VsInstallPath $vs -SkipAutomaticLocation -DevCmdArguments '-arch=x64 -host_arch=x64' | Out-Null
New-Item -ItemType Directory -Path $out -Force | Out-Null

Push-Location $out
try {
    & cl.exe /nologo /EHsc /std:c++latest /W4 /WX /O2 /DGPUPARTICLES_MESH_LOADER_OFFLINE=1 /I "$srcFeat" "$PSScriptRoot\mesh_emission_probe.cpp" "$srcFeat\GPUParticlesMeshLoader.cpp" /Fe:mesh_emission_probe.exe /link d3d11.lib d3dcompiler.lib
    if ($LASTEXITCODE -ne 0) { throw "mesh_emission_probe compilation failed ($LASTEXITCODE)" }

    $areaBin       = 'mesh_emission_area.bin'
    $scanBin       = 'mesh_emission_scan_blocks.bin'
    $addBin        = 'mesh_emission_add_offsets.bin'
    $emitBin       = 'mesh_emission_emit.bin'
    $capStaticBin       = 'mesh_emission_capture_static.bin'
    $capSkinnedBin      = 'mesh_emission_capture_skinned.bin'
    $capSkinnedMsnVcBin = 'mesh_emission_capture_skinned_msn_vc.bin'
    $smoothAccumBin     = 'mesh_emission_smooth_accum.bin'

    & $fxc /nologo /T cs_5_0 /E main /Ges /O3 /WX /I $particles /Fo $areaBin (Join-Path $particles 'GPUParticles\MeshEmissionAreaCS.hlsl')
    if ($LASTEXITCODE -ne 0) { throw "AreaCS compile failed ($LASTEXITCODE)" }
    & $fxc /nologo /T cs_5_0 /E ScanBlocks /Ges /O3 /WX /I $particles /Fo $scanBin (Join-Path $particles 'GPUParticles\MeshEmissionScanCS.hlsl')
    if ($LASTEXITCODE -ne 0) { throw "ScanBlocks compile failed ($LASTEXITCODE)" }
    & $fxc /nologo /T cs_5_0 /E AddBlockOffsets /Ges /O3 /WX /I $particles /Fo $addBin (Join-Path $particles 'GPUParticles\MeshEmissionScanCS.hlsl')
    if ($LASTEXITCODE -ne 0) { throw "AddBlockOffsets compile failed ($LASTEXITCODE)" }
    & $fxc /nologo /T cs_5_0 /E main /Ges /O3 /WX /I $particles /I $pkgShaders /Fo $emitBin (Join-Path $particles 'GPUParticles\EmitCS.hlsl')
    if ($LASTEXITCODE -ne 0) { throw "EmitCS compile failed ($LASTEXITCODE)" }
    & $fxc /nologo /T vs_5_0 /E main /Ges /O3 /WX /I $particles /I $pkgShaders /Fo $capStaticBin (Join-Path $particles 'GPUParticles\MeshEmissionCaptureVS.hlsl')
    if ($LASTEXITCODE -ne 0) { throw "CaptureVS static compile failed ($LASTEXITCODE)" }
    & $fxc /nologo /T vs_5_0 /E main /D SKINNED=1 /Ges /O3 /WX /I $particles /I $pkgShaders /Fo $capSkinnedBin (Join-Path $particles 'GPUParticles\MeshEmissionCaptureVS.hlsl')
    if ($LASTEXITCODE -ne 0) { throw "CaptureVS skinned compile failed ($LASTEXITCODE)" }
    & $fxc /nologo /T vs_5_0 /E main /D SKINNED=1 /D MODELSPACENORMALS=1 /D VC=1 /Ges /O3 /WX /I $particles /I $pkgShaders /Fo $capSkinnedMsnVcBin (Join-Path $particles 'GPUParticles\MeshEmissionCaptureVS.hlsl')
    if ($LASTEXITCODE -ne 0) { throw "CaptureVS skinned MSN+VC compile failed ($LASTEXITCODE)" }
    & $fxc /nologo /T cs_5_0 /E AccumulateNormals /Ges /O3 /WX /I $particles /Fo $smoothAccumBin (Join-Path $particles 'GPUParticles\MeshEmissionSmoothCS.hlsl')
    if ($LASTEXITCODE -ne 0) { throw "SmoothAccumCS compile failed ($LASTEXITCODE)" }

    & '.\mesh_emission_probe.exe' $areaBin $scanBin $addBin $emitBin $capStaticBin $capSkinnedBin $capSkinnedMsnVcBin $smoothAccumBin
    if ($LASTEXITCODE -ne 0) { throw "mesh_emission_probe failed ($LASTEXITCODE)" }
} finally {
    Pop-Location
}
Write-Output 'GPUPARTICLES_MESH_EMISSION_EXIT=0'
