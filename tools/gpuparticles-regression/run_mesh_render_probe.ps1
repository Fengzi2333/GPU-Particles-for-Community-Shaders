param([Parameter(Mandatory=$true)][string]$Run)
$ErrorActionPreference='Stop'
$root=(Resolve-Path (Join-Path $PSScriptRoot '..\..')).Path
if($Run -notmatch '^[A-Za-z0-9_-]+$'){throw 'New run name required'}
$out=Join-Path $root "CommunityShaders\build\ALL\mesh-20261114\render01\$Run"
if(Test-Path $out){throw 'Refusing overwrite'}
New-Item -ItemType Directory $out | Out-Null
$vs='C:\Program Files\Microsoft Visual Studio\18\Community'
Import-Module (Join-Path $vs 'Common7\Tools\Microsoft.VisualStudio.DevShell.dll')
Enter-VsDevShell -VsInstallPath $vs -SkipAutomaticLocation -DevCmdArguments '-arch=x64 -host_arch=x64' | Out-Null
$fxc='C:\Program Files (x86)\Windows Kits\10\bin\10.0.26100.0\x64\fxc.exe'
$feature=Join-Path $root 'CommunityShaders\features\GPUParticles\Shaders'
$common=Join-Path $root 'CommunityShaders\package\Shaders'
$aio=Join-Path $root 'CommunityShaders\build\ALL\aio\Shaders'
New-Item -ItemType Directory "$out\sources" | Out-Null
Copy-Item "$feature\GPUParticles" "$out\sources\GPUParticles" -Recurse
Copy-Item "$common\Common" "$out\sources\Common" -Recurse
Copy-Item $aio "$out\sources\aio" -Recurse
foreach($name in @('Dynamic Cubemaps','Exponential Height Fog','IBL','Skylighting','Light Limit Fix','Inverse Square Lighting','Volumetric Shadows')){
 Copy-Item (Join-Path $root "CommunityShaders\features\$name\Shaders\*") "$out\sources" -Recurse -Force
}
Copy-Item "$PSScriptRoot\mesh_render*" "$out\sources"
Copy-Item $MyInvocation.MyCommand.Path "$out\sources\run_mesh_render_probe.ps1"
$feature="$out\sources"; $common=$feature; $aio="$out\sources\aio"
foreach($stage in @('MeshRenderVS','RenderVS')){
 $name=if($stage -eq 'RenderVS'){'legacy-vs'}else{'vs-sorted'}
 & $fxc /nologo /T vs_5_0 /E main /D GPUPARTICLES_SORTED_LIST=1 /I $feature /I $common /I $aio /Fo "$out\$name.bin" "$feature\GPUParticles\$stage.hlsl"
 if($LASTEXITCODE -ne 0){throw 'VS compile failed'}
}
foreach($mode in @('cross','ribbon')){
 $define=if($mode -eq 'cross'){'GPUPARTICLES_CROSS_BILLBOARD=1'}else{'GPUPARTICLES_RIBBON_RENDER=1'}
 foreach($stage in @('MeshRenderVS','RenderVS')){
  $name=if($stage -eq 'RenderVS'){"legacy-$mode"}else{"vs-$mode"}
  $ErrorActionPreference='Continue'
  & $fxc /nologo /T vs_5_0 /E main /D GPUPARTICLES_SORTED_LIST=1 /D $define /I $feature /I $common /I $aio /Fo "$out\$name.bin" "$feature\GPUParticles\$stage.hlsl" 2>&1 | Tee-Object "$out\$name-compile.txt" | Out-Host
  $ErrorActionPreference='Stop'
  if($LASTEXITCODE -ne 0){throw 'Legacy shape compile failed'}
 }
}
$ErrorActionPreference='Continue'
& $fxc /nologo /T ps_5_0 /E main /D PSHADER=1 /I $feature /I $common /I $aio /Fo "$out\mesh-ps.bin" "$feature\GPUParticles\MeshRenderPS.hlsl" 2>&1 | Tee-Object "$out\mesh-ps-compile.txt" | Out-Host
$ErrorActionPreference='Stop'
if($LASTEXITCODE -ne 0){throw 'PS compile failed'}
& $fxc /nologo /T vs_5_0 /E main /I $feature /Fo "$out\fixture-vs.bin" "$PSScriptRoot\mesh_render_ps_fixture.hlsl"
if($LASTEXITCODE -ne 0){throw 'Fixture VS compile failed'}
Push-Location $out
try{
 & cl.exe /nologo /std:c++20 /EHsc /O2 /fp:precise "$PSScriptRoot\mesh_render_probe.cpp" "/Fe:$out\mesh_render_probe.exe" /link d3d11.lib d3dcompiler.lib
 if($LASTEXITCODE -ne 0){throw 'Host compile failed'}
 & "$out\mesh_render_probe.exe" $out | Tee-Object "$out\result.txt"
 if($LASTEXITCODE -ne 0){throw 'WARP VS assertions failed'}
 & cl.exe /nologo /std:c++20 /EHsc /O2 /fp:precise "$PSScriptRoot\mesh_render_ps_probe.cpp" "/Fe:$out\mesh_render_ps_probe.exe" /link d3d11.lib d3dcompiler.lib
 if($LASTEXITCODE -ne 0){throw 'PS Host compile failed'}
 & "$out\mesh_render_ps_probe.exe" $out | Tee-Object "$out\ps-result.txt"
 if($LASTEXITCODE -ne 0){throw 'WARP PS assertions failed'}
}finally{Pop-Location}
Get-ChildItem "$out\sources" -Recurse -File | Get-FileHash -Algorithm SHA256 | Export-Csv "$out\source_sha256.csv" -NoTypeInformation -Encoding UTF8
