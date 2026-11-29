param([Parameter(Mandatory=$true)][string]$Run)
$ErrorActionPreference='Stop'
$root=(Resolve-Path (Join-Path $PSScriptRoot '..\..')).Path
if($Run -notmatch '^[A-Za-z0-9_-]+$'){throw 'A new simple run name is required'}
$out=Join-Path $root "CommunityShaders\build\ALL\mesh-20261114\environment-pixel01\$Run"
if(Test-Path -LiteralPath $out){throw 'Refusing to overwrite historical evidence'}
New-Item -ItemType Directory -Path $out | Out-Null
$source=Join-Path $out 'sources'
New-Item -ItemType Directory -Path $source | Out-Null
$manifest=New-Object System.Collections.Generic.List[object]
function SnapshotTree([string]$From,[string]$To){
 if(Test-Path -LiteralPath $To){throw 'Snapshot destination already exists'}
 Copy-Item -LiteralPath $From -Destination $To -Recurse
 foreach($file in Get-ChildItem -LiteralPath $From -Recurse -File){$manifest.Add([pscustomobject]@{Source=$file.FullName;SHA256=(Get-FileHash -LiteralPath $file.FullName -Algorithm SHA256).Hash})}
}
SnapshotTree (Join-Path $root 'CommunityShaders\package\Shaders\Common') (Join-Path $source 'Common')
foreach($entry in @(@('GPUParticles','GPUParticles'),@('Dynamic Cubemaps','DynamicCubemaps'),@('Exponential Height Fog','ExponentialHeightFog'),@('IBL','IBL'),@('Skylighting','Skylighting'),@('Light Limit Fix','LightLimitFix'),@('Inverse Square Lighting','InverseSquareLighting'),@('Volumetric Shadows','VolumetricShadows'))){
 SnapshotTree (Join-Path $root "CommunityShaders\features\$($entry[0])\Shaders\$($entry[1])") (Join-Path $source $entry[1])
}
$cppSources=@('mesh_environment_pixel_probe.cpp','mesh_render_probe.cpp','mesh_render_ps_fixture.hlsl','run_mesh_environment_pixel_probe.ps1')
foreach($name in $cppSources){$path=Join-Path $PSScriptRoot $name;Copy-Item -LiteralPath $path -Destination (Join-Path $source $name);$manifest.Add([pscustomobject]@{Source=$path;SHA256=(Get-FileHash -LiteralPath $path).Hash})}
foreach($name in @('GPUParticlesMeshGpu.h','GPUParticlesMeshConfig.h','GPUParticlesMeshPaths.h','GPUParticlesCross.h','GPUParticlesMaterial.h')){$path=Join-Path $root "CommunityShaders\src\Features\$name";Copy-Item -LiteralPath $path -Destination (Join-Path $source $name);$manifest.Add([pscustomobject]@{Source=$path;SHA256=(Get-FileHash -LiteralPath $path).Hash})}
$manifest | Export-Csv "$out\source_sha256.csv" -Encoding UTF8 -NoTypeInformation
$utf8=New-Object Text.UTF8Encoding($false)
function Native([string]$Program,[string[]]$Arguments,[string]$Name){
 $ErrorActionPreference='Continue'
 & $Program @Arguments 2>&1 | ForEach-Object { $line=$_.ToString();if($line -notmatch '^(Opening file|Current working dir|Resolved to)'){Write-Host $line};Add-Content -LiteralPath "$out\$Name.log" -Value $line -Encoding UTF8 }
 $code=$LASTEXITCODE
 $ErrorActionPreference='Stop'
 [IO.File]::WriteAllText("$out\$Name.exit.txt",[string]$code,$utf8)
 Write-Host "$Name EXIT=$code"
 return $code
}
$vs='C:\Program Files\Microsoft Visual Studio\18\Community'
Import-Module (Join-Path $vs 'Common7\Tools\Microsoft.VisualStudio.DevShell.dll')
Enter-VsDevShell -VsInstallPath $vs -SkipAutomaticLocation -DevCmdArguments '-arch=x64 -host_arch=x64' | Out-Null
$code=Native 'cl.exe' @('/nologo','/Bv','/std:c++20','/EHsc','/O2','/Zi','/fp:precise',"/Fd$out\environment-host.pdb","/Fo$out\environment-host.obj","/Fe$out\mesh_environment_pixel_probe.exe","$PSScriptRoot\mesh_environment_pixel_probe.cpp",'/link','d3d11.lib','d3dcompiler.lib','dxguid.lib','/DEBUG',"/PDB:$out\environment-link.pdb") 'host-compile'
if($code -ne 0){throw 'Environment pixel host compilation failed'}
$fxc='C:\Program Files (x86)\Windows Kits\10\bin\10.0.26100.0\x64\fxc.exe'
$code=Native $fxc @('/nologo','/T','vs_5_0','/E','main','/Zi','/O3','/Vi','/I',$source,'/Fo',"$out\fixture-vs.bin","$source\mesh_render_ps_fixture.hlsl") 'fixture-vs-compile'
if($code -ne 0){throw 'Fixture vertex stage failed'}
$surface=[IO.File]::ReadAllText("$source\GPUParticles\MeshSurfaceLighting.hlsli",[Text.Encoding]::UTF8)
$dynamic=[IO.File]::ReadAllText("$source\DynamicCubemaps\DynamicCubemaps.hlsli",[Text.Encoding]::UTF8)
foreach($variant in @('production-ibl','production-skylighting','negative-authorization','negative-fixed-roughness','negative-environment-times-T')){
 $dir=Join-Path $out $variant
 New-Item -ItemType Directory -Path $dir | Out-Null
 $include=$source
 if($variant.StartsWith('negative-')){
  $include=Join-Path $dir 'override'
  New-Item -ItemType Directory -Path $include | Out-Null
  if($variant -eq 'negative-fixed-roughness'){
   New-Item -ItemType Directory -Path "$include\DynamicCubemaps" | Out-Null
   $mutant=$dynamic.Replace('float level = roughness * 8.0;','float level = 0.5 * 8.0;')
   if($mutant -eq $dynamic){throw 'Fixed roughness mutation anchor missing'}
   [IO.File]::WriteAllText("$include\DynamicCubemaps\DynamicCubemaps.hlsli",$mutant,$utf8)
  }else{
   New-Item -ItemType Directory -Path "$include\GPUParticles" | Out-Null
   if($variant -eq 'negative-authorization'){$mutant=$surface.Replace('if ((MeshLightingPublication.x&8)!=0)','if (true)')}
   else{$mutant=$surface.Replace('SurfaceMetallicRoughness::Lobes indirect=','specularAmbient *= ShadowSampling::GetVolumeTransmittance(absolute);'+[Environment]::NewLine+'    SurfaceMetallicRoughness::Lobes indirect=')}
   if($mutant -eq $surface){throw 'Surface mutation anchor missing'}
   [IO.File]::WriteAllText("$include\GPUParticles\MeshSurfaceLighting.hlsli",$mutant,$utf8)
  }
 }
 $args=@('/nologo','/T','ps_5_0','/E','main','/Zi','/O3','/Vi','/D','PSHADER=1','/D','IBL=1','/I',$include,'/I',$source,'/Fo',"$dir\mesh-ps.bin","$source\GPUParticles\MeshRenderPS.hlsl")
 if($variant -eq 'production-skylighting'){$args+=@('/D','SKYLIGHTING=1')}
 $code=Native $fxc $args "$variant-ps-compile"
 if($code -ne 0){throw "Actual Mesh pixel stage failed: $variant"}
 $code=Native "$out\mesh_environment_pixel_probe.exe" @("$dir\mesh-ps.bin","$out\fixture-vs.bin",$dir) "$variant-run"
 if(-not $variant.StartsWith('negative-') -and $code -ne 0){throw "Production environment assertions failed: $variant"}
 if($variant.StartsWith('negative-') -and $code -ne 2){throw "Compiled mutant escaped original assertions: $variant"}
}
$ErrorActionPreference='Stop'
foreach($entry in $manifest){if((Get-FileHash -LiteralPath $entry.Source).Hash -ne $entry.SHA256){throw "Read-only production/test source changed during run: $($entry.Source)"}}
$artifacts=@(Get-ChildItem -LiteralPath $out -Recurse -File | Where-Object { $_.Name -ne 'artifact_sha256.csv' })
$artifacts | Get-FileHash -Algorithm SHA256 | Export-Csv "$out\artifact_sha256.csv" -NoTypeInformation -Encoding UTF8
Write-Host "MESH_ENVIRONMENT_PIXEL_SUITE=PASS $out; production PS numerics and three compiled negative controls"
exit 0
