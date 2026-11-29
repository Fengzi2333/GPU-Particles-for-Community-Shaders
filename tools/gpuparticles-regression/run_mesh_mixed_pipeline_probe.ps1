param([Parameter(Mandatory=$true)][string]$Run,[UInt64]$BudgetBytes=268435456,[UInt32]$TriangleLimit=1048576)
$ErrorActionPreference='Stop'
$root=(Resolve-Path (Join-Path $PSScriptRoot '..\..')).Path
if($Run -notmatch '^[A-Za-z0-9_-]+$'){throw 'New run name required'}
$out=Join-Path $root "CommunityShaders\build\ALL\mesh-20261114\mixed-pipeline01\$Run"
if(Test-Path -LiteralPath $out){throw 'Refusing overwrite: choose a new run'}
New-Item -ItemType Directory $out | Out-Null
$utf8=New-Object Text.UTF8Encoding($false)
function Native([string]$Program,[string[]]$Argv,[string]$Stem){
 $p=Start-Process -FilePath $Program -ArgumentList $Argv -WorkingDirectory $out -NoNewWindow -Wait -PassThru -RedirectStandardOutput "$out\$Stem.stdout.txt" -RedirectStandardError "$out\$Stem.stderr.txt"
 [IO.File]::WriteAllText("$out\$Stem.exit.txt",[string]$p.ExitCode,$utf8)
 Write-Host "$Stem EXIT=$($p.ExitCode)"
 return $p.ExitCode
}
$vs='C:\Program Files\Microsoft Visual Studio\18\Community'
Import-Module (Join-Path $vs 'Common7\Tools\Microsoft.VisualStudio.DevShell.dll')
Enter-VsDevShell -VsInstallPath $vs -SkipAutomaticLocation -DevCmdArguments '-arch=x64 -host_arch=x64' | Out-Null
$fxc='C:\Program Files (x86)\Windows Kits\10\bin\10.0.26100.0\x64\fxc.exe'
$src="$out\sources"
New-Item -ItemType Directory "$src\CommunityShaders\src\Features","$src\CommunityShaders\src\Utils" | Out-Null
New-Item -ItemType Directory "$src\tools\gpuparticles-regression" | Out-Null
Copy-Item "$root\CommunityShaders\features\GPUParticles\Shaders\GPUParticles" "$src\GPUParticles" -Recurse
Copy-Item "$root\CommunityShaders\package\Shaders\Common" "$src\Common" -Recurse
# Keep generated shared feature includes available, then override their implementation
# directories with this run's immutable working-tree source snapshots.
Copy-Item "$root\CommunityShaders\build\ALL\aio\Shaders" "$src\aio" -Recurse
foreach($name in @('Dynamic Cubemaps','Exponential Height Fog','IBL','Skylighting','Light Limit Fix','Inverse Square Lighting','Volumetric Shadows')){Copy-Item (Join-Path $root "CommunityShaders\features\$name\Shaders\*") $src -Recurse -Force}
$headers=@(foreach($name in @('GPUParticlesMeshGeometryRuntime.h','GPUParticlesMeshGeometry.h','GPUParticlesRibbonBindings.h','GPUParticlesMeshGpu.h','GPUParticlesMeshConfig.h','GPUParticlesCross.h','GPUParticlesMaterial.h','GPUParticlesMeshPaths.h')){Get-Item "$root\CommunityShaders\src\Features\$name"})+@(Get-Item "$root\CommunityShaders\src\Buffer.h","$root\CommunityShaders\src\Utils\D3D11ScopedBindings.h")
$before=@{};foreach($f in $headers){$before[$f.FullName]=(Get-FileHash $f.FullName -Algorithm SHA256).Hash;$dest=Join-Path $src ($f.DirectoryName.Substring($root.Length+1));Copy-Item $f.FullName $dest}
Copy-Item "$PSScriptRoot\mesh_mixed_pipeline_probe.cpp" "$src\tools\gpuparticles-regression"
Copy-Item $MyInvocation.MyCommand.Path $src
# A successful compilation with deliberately broken shape decoding, not a compiler-error control.
$meshVS=[IO.File]::ReadAllText("$src\GPUParticles\MeshRenderVS.hlsl")
$needle='uint plane=reference.y/2, corner=corners[(reference.y%2)*3+vertexID];'
if(-not $meshVS.Contains($needle)){throw 'Negative mutation anchor changed'}
[IO.File]::WriteAllText("$src\GPUParticles\mesh_mixed_pipeline_negative.hlsl",$meshVS.Replace($needle,'uint plane=reference.y/2, corner=corners[vertexID];'),$utf8)
Get-ChildItem $src -Recurse -File | Get-FileHash -Algorithm SHA256 | Select-Object Path,Hash | Export-Csv "$out\source_sha256.csv" -NoTypeInformation -Encoding UTF8
$include=@('/I',('"'+$src+'"'),'/I',('"'+$src+'\aio"'))
foreach($stage in @('SortBuildCS','RibbonSortBuildCS','SortHistogramCS','SortScanCS','SortScatterCS')){
 $a=@('/nologo','/WX','/Ges','/T','cs_5_0','/E','main')+$include+@('/Fo',('"'+$out+'\'+$stage+'.bin"'),('"'+$src+'\GPUParticles\'+$stage+'.hlsl"'))
 if((Native $fxc $a "compile_$stage") -ne 0){throw "Actual stage compile failed: $stage"}
}
foreach($pair in @(@('mesh-vs','MeshRenderVS'),@('legacy-vs','RenderVS'),@('negative-vs','mesh_mixed_pipeline_negative'))){
 $a=@('/nologo','/Ges','/T','vs_5_0','/E','main','/D','GPUPARTICLES_SORTED_LIST=1','/D','GPUPARTICLES_CROSS_BILLBOARD=1','/D','GPUPARTICLES_RIBBON_RENDER=1')+$include+@('/Fo',('"'+$out+'\'+$pair[0]+'.bin"'),('"'+$src+'\GPUParticles\'+$pair[1]+'.hlsl"'))
 if((Native $fxc $a ('compile_'+$pair[0])) -ne 0){throw "Actual VS compile failed: $($pair[0])"}
}
$a=@('/nologo','/T','ps_5_0','/E','main','/D','PSHADER=1','/D','GPUPARTICLES_RIBBON_RENDER=1')+$include+@('/Fo',('"'+$out+'\mesh-ps.bin"'),('"'+$src+'\GPUParticles\MeshRenderPS.hlsl"'))
if((Native $fxc $a 'compile_mesh-ps') -ne 0){throw 'Actual MeshRenderPS compile failed'}
$a=@('/nologo','/std:c++20','/EHsc','/O2','/fp:precise','/W4','/showIncludes',('"'+$src+'\tools\gpuparticles-regression\mesh_mixed_pipeline_probe.cpp"'),('/Fe:"'+$out+'\mesh_mixed_pipeline_probe.exe"'),'/link','d3d11.lib','d3dcompiler.lib','dxguid.lib','windowsapp.lib')
if((Native (Get-Command cl.exe).Source $a 'host_compile') -ne 0){throw 'Host compile failed'}
$exe="$out\mesh_mixed_pipeline_probe.exe"
$exit=Native $exe @(('"'+$src+'"'),('"'+$out+'"'),'positive',[string]$BudgetBytes,[string]$TriangleLimit) 'warp_positive'
foreach($f in $headers){if((Get-FileHash $f.FullName -Algorithm SHA256).Hash -ne $before[$f.FullName]){throw "Header changed during run: $($f.FullName)"}}
if($exit -ne 0){throw 'Positive cross-stage assertions failed; preserve RED evidence'}
New-Item -ItemType Directory "$out\negative" | Out-Null
Copy-Item "$out\*.bin" "$out\negative"
$negative=Native $exe @(('"'+$src+'"'),('"'+$out+'\negative"'),'negative',[string]$BudgetBytes,[string]$TriangleLimit) 'warp_negative'
if($negative -ne 2){throw 'Successfully compiled negative did not fail original assertions'}
$failure=[IO.File]::ReadAllText("$out\warp_negative.stderr.txt")
if(-not $failure.Contains('real old strip equality')){throw 'Negative failed for an unrelated reason'}
Get-ChildItem $out -Recurse -File | Where-Object {$_.Name -ne 'artifact_sha256.csv'} | Get-FileHash -Algorithm SHA256 | Select-Object Path,Hash | Export-Csv "$out\artifact_sha256.csv" -NoTypeInformation -Encoding UTF8
Write-Host 'MIXED_PIPELINE=PASS; negative compiled and original legacy-strip assertion rejected it; no main/game/PBR acceptance.'
