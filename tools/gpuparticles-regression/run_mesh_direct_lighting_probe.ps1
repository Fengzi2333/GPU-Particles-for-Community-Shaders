param([Parameter(Mandatory=$true)][string]$Run)
$ErrorActionPreference='Stop'
$root=(Resolve-Path (Join-Path $PSScriptRoot '..\..')).Path
if($Run -notmatch '^[A-Za-z0-9_-]+$'){throw 'New simple run name required'}
$out=Join-Path $root "CommunityShaders\build\ALL\mesh-20261114\direct-lighting01\$Run"
if(Test-Path -LiteralPath $out){throw 'Refusing to overwrite evidence'}
New-Item -ItemType Directory -Path "$out\sources" | Out-Null
$source="$out\sources"
$utf8=New-Object Text.UTF8Encoding($false)
$manifest=New-Object System.Collections.Generic.List[object]
function Track([string]$Path){$manifest.Add([pscustomobject]@{Source=$Path;Before=(Get-FileHash -LiteralPath $Path).Hash})}
function Snapshot([string]$From,[string]$To){Copy-Item -LiteralPath $From -Destination $To -Recurse;foreach($f in Get-ChildItem -LiteralPath $From -File -Recurse){Track $f.FullName}}
Snapshot "$root\CommunityShaders\package\Shaders\Common" "$source\Common"
foreach($entry in @(@('GPUParticles','GPUParticles'),@('Dynamic Cubemaps','DynamicCubemaps'),@('Exponential Height Fog','ExponentialHeightFog'),@('IBL','IBL'),@('Skylighting','Skylighting'),@('Light Limit Fix','LightLimitFix'),@('Inverse Square Lighting','InverseSquareLighting'),@('Volumetric Shadows','VolumetricShadows'))){Snapshot "$root\CommunityShaders\features\$($entry[0])\Shaders\$($entry[1])" "$source\$($entry[1])"}
foreach($name in @('mesh_direct_lighting_probe.cpp','mesh_direct_lighting_fixture.hlsl','run_mesh_direct_lighting_probe.ps1','mesh_environment_pixel_probe.cpp','mesh_render_probe.cpp')){Track "$PSScriptRoot\$name";Copy-Item -LiteralPath "$PSScriptRoot\$name" -Destination "$source\$name"}
foreach($name in @('GPUParticlesMeshGpu.h','GPUParticlesMeshConfig.h','GPUParticlesMeshPaths.h','GPUParticlesCross.h','GPUParticlesMaterial.h','GPUParticlesMeshLightingSources.h')){Track "$root\CommunityShaders\src\Features\$name";Copy-Item -LiteralPath "$root\CommunityShaders\src\Features\$name" -Destination "$source\$name"}
# Narrow fixture reuse: helpers only, never executes old environment or render tests.
$old=[IO.File]::ReadAllText("$PSScriptRoot\mesh_environment_pixel_probe.cpp")
$prefix=$old.Substring(0,$old.IndexOf('int main(int argc'))
[IO.File]::WriteAllText("$source\mesh_direct_lighting_support.h",$prefix,$utf8)
$historicalRoot="$root\CommunityShaders\build\ALL\mesh-20261114\direct-lighting01\run04"
Track "$historicalRoot\sources\GPUParticles\MeshSurfaceLighting.hlsli"
Track "$historicalRoot\mesh_direct_lighting_probe.exe"
Track "$historicalRoot\sources\mesh_direct_lighting_probe.cpp"
$manifest | Export-Csv "$out\source_before.csv" -NoTypeInformation -Encoding UTF8
function Native([string]$Program,[string[]]$Arguments,[string]$Name){
 $quoted=@($Arguments | ForEach-Object {'"'+$_+'"'})
 [IO.File]::WriteAllText("$out\$Name.command.txt",$Program+' '+($quoted -join ' '),$utf8)
 # Wait only on actual compiler/executable PID, not its vctip descendants.
 $p=Start-Process -FilePath $Program -ArgumentList $quoted -RedirectStandardOutput "$out\$Name.stdout.log" -RedirectStandardError "$out\$Name.stderr.log" -PassThru -NoNewWindow
 $handle=$p.Handle;$p.WaitForExit();$code=$p.ExitCode
 if($null -eq $code){throw "Missing native process exit: $Name"}
 [IO.File]::WriteAllText("$out\$Name.exit.txt",[string]$code,$utf8)
 Write-Host "$Name EXIT=$code"
 return $code
}
$vs='C:\Program Files\Microsoft Visual Studio\18\Community'
Import-Module "$vs\Common7\Tools\Microsoft.VisualStudio.DevShell.dll"
Enter-VsDevShell -VsInstallPath $vs -SkipAutomaticLocation -DevCmdArguments '-arch=x64 -host_arch=x64' | Out-Null
$code=Native 'cl.exe' @('/nologo','/Bv','/std:c++20','/EHsc','/O2','/Zi','/fp:precise',"/I$source","/I$PSScriptRoot","/Fd$out\host.pdb","/Fo$out\host.obj","/Fe$out\mesh_direct_lighting_probe.exe","$PSScriptRoot\mesh_direct_lighting_probe.cpp",'/link','d3d11.lib','d3dcompiler.lib','dxguid.lib','/DEBUG',"/PDB:$out\link.pdb") 'host-compile'
if($code -ne 0){throw 'Host compilation failed'}
# The historical executable predates the public b5 render-frame input. Rebuild
# its exact old CPU oracle with ONLY that fixture input initialized; otherwise
# darkness from an unstamped frame would masquerade as a numerical rejection.
$oldOracle=[IO.File]::ReadAllText("$historicalRoot\sources\mesh_direct_lighting_probe.cpp")
$hook='Reflection refl(pb,out);Constants cs(g);'
if($oldOracle.IndexOf($hook) -lt 0 -or $oldOracle.IndexOf($hook) -ne $oldOracle.LastIndexOf($hook)){throw 'Historical fixture frame hook changed'}
$frameInput='cs.set(refl.find("FrameCountAlwaysActive"),7u);'
$adaptedOracle=$oldOracle.Replace($hook,$hook+$frameInput)
if($adaptedOracle.Replace($hook+$frameInput,$hook) -cne $oldOracle){throw 'Historical oracle changed beyond frame input'}
[IO.File]::WriteAllText("$source\historical-oracle-frame-adapter.cpp",$adaptedOracle,$utf8)
$code=Native 'cl.exe' @('/nologo','/std:c++20','/EHsc','/O2','/fp:precise',"/I$source","/I$PSScriptRoot","/Fo$out\historical-oracle.obj","/Fe$out\historical-oracle.exe","$source\historical-oracle-frame-adapter.cpp",'/link','d3d11.lib','d3dcompiler.lib','dxguid.lib') 'historical-oracle-compile'
if($code -ne 0){throw 'Historical oracle fixture compilation failed'}
$fxc='C:\Program Files (x86)\Windows Kits\10\bin\10.0.26100.0\x64\fxc.exe'
$code=Native $fxc @('/nologo','/T','vs_5_0','/E','main','/Zi','/O3','/Vi','/I',$source,'/Fo',"$out\fixture-vs.bin","$source\mesh_direct_lighting_fixture.hlsl") 'fixture-vs-compile'
if($code -ne 0){throw 'Fixture compilation failed'}
$original=[IO.File]::ReadAllText("$source\GPUParticles\MeshSurfaceLighting.hlsli")
$point=[IO.File]::ReadAllText("$source\GPUParticles\PointLighting.hlsli")
$failed=$false
foreach($variant in @('production','production-skylighting','negative-pre-conversion-T','negative-direction','negative-solar-T-leak','negative-normalization')){
 $dir="$out\$variant";New-Item -ItemType Directory -Path $dir | Out-Null;$include=$source
 if($variant.StartsWith('negative-')){
  $include="$dir\override";New-Item -ItemType Directory -Path "$include\GPUParticles" | Out-Null
  if($variant -eq 'negative-direction'){$mutant=$point.Replace('delta / distance, SurfaceMetallicRoughness::FromTraditionalLight(','float3(0,0,1), SurfaceMetallicRoughness::FromTraditionalLight(');if($mutant -eq $point){throw 'Direction anchor missing'};[IO.File]::WriteAllText("$include\GPUParticles\PointLighting.hlsli",$mutant,$utf8)}
  elseif($variant -eq 'negative-normalization'){
   New-Item -ItemType Directory -Path "$include\Common" | Out-Null
   $surface=[IO.File]::ReadAllText("$source\Common\SurfaceMetallicRoughness.hlsli")
   $mutant=$surface.Replace('return lightColor * Color::PBRLightingCompensation;','return lightColor;');if($mutant -eq $surface){throw 'Normalization anchor missing'}
   [IO.File]::WriteAllText("$include\Common\SurfaceMetallicRoughness.hlsli",$mutant,$utf8)
  }elseif($variant -eq 'negative-pre-conversion-T'){
   # Compile the exact historical production implementation, not a guessed mutation.
   $historical="$root\CommunityShaders\build\ALL\mesh-20261114\direct-lighting01\run04\sources\GPUParticles\MeshSurfaceLighting.hlsli"
   # Historical source was tracked before compilation.
   Copy-Item -LiteralPath $historical -Destination "$include\GPUParticles\MeshSurfaceLighting.hlsli"
  }else{$anchor='if ((MeshLightingPublication.x&16)!=0) pointResult=GPUParticles_GatherPointLighting(absolute,material,N,V);';$mutant=$original.Replace($anchor,$anchor+' pointResult.diffuse*=volumeTransmittance; pointResult.specular*=volumeTransmittance;');if($mutant -eq $original){throw 'T leakage anchor missing'};[IO.File]::WriteAllText("$include\GPUParticles\MeshSurfaceLighting.hlsli",$mutant,$utf8)}
 }
 $args=@('/nologo','/T','ps_5_0','/E','main','/Zi','/O3','/Vi','/D','PSHADER=1','/D','IBL=1','/I',$include,'/I',$source,'/Fo',"$dir\mesh-ps.bin","$source\GPUParticles\MeshRenderPS.hlsl")
 if($variant -eq 'production-skylighting'){$args+=@('/D','SKYLIGHTING=1')}
 $code=Native $fxc $args "$variant-compile"
 if($code -ne 0){$failed=$true;continue}
 $code=Native "$out\mesh_direct_lighting_probe.exe" @("$dir\mesh-ps.bin","$out\fixture-vs.bin",$dir) "$variant-run"
 if($variant.StartsWith('negative-')){if($code -ne 2){$failed=$true}}elseif($code -ne 0){$failed=$true}
 if($variant -eq 'production'){
  $oldOut="$out\old-oracle-vs-fixed-production";New-Item -ItemType Directory -Path $oldOut | Out-Null
  $oldCode=Native "$out\historical-oracle.exe" @("$dir\mesh-ps.bin","$out\fixture-vs.bin",$oldOut) 'old-oracle-vs-fixed-production-run'
  if($oldCode -ne 2){$failed=$true}
  $oldFailure=[IO.File]::ReadAllText("$out\old-oracle-vs-fixed-production-run.stderr.log")
  if(-not $oldFailure.Contains('solar_diffuse_Tstate1')){$failed=$true}
 }
}
$after=foreach($entry in $manifest){$hash=(Get-FileHash -LiteralPath $entry.Source).Hash;[pscustomobject]@{Source=$entry.Source;Before=$entry.Before;After=$hash;Unchanged=($hash -eq $entry.Before)};if($hash -ne $entry.Before){$failed=$true}}
$after | Export-Csv "$out\source_after.csv" -NoTypeInformation -Encoding UTF8
$artifacts=@(Get-ChildItem -LiteralPath $out -Recurse -File | Where-Object { $_.Name -ne 'artifact_sha256.csv' })
$artifacts | Get-FileHash -Algorithm SHA256 | Export-Csv "$out\artifact_sha256.csv" -NoTypeInformation -Encoding UTF8
if($failed){Write-Host "MESH_DIRECT_LIGHTING_SUITE=RED $out";exit 2}
Write-Host "MESH_DIRECT_LIGHTING_SUITE=PASS $out"
exit 0
