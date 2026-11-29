param([Parameter(Mandatory=$true)][ValidatePattern('^[A-Za-z0-9_-]+$')][string]$Run)
$ErrorActionPreference='Stop'
$root=(Resolve-Path (Join-Path $PSScriptRoot '..\..')).Path
$out=Join-Path $root "CommunityShaders\build\ALL\mesh-20261114\legacy-pixel01\$Run"
if(Test-Path -LiteralPath $out){throw 'Refusing to overwrite evidence'}
New-Item -ItemType Directory $out | Out-Null
$utf8=New-Object Text.UTF8Encoding($false)
function Native([string]$Program,[string[]]$Arguments,[string]$Stem){
 $p=Start-Process -FilePath $Program -ArgumentList $Arguments -WorkingDirectory $out -NoNewWindow -Wait -PassThru -RedirectStandardOutput "$out\$Stem.stdout.txt" -RedirectStandardError "$out\$Stem.stderr.txt"
 [IO.File]::WriteAllText("$out\$Stem.exit.txt",[string]$p.ExitCode,$utf8)
 Write-Host "$Stem EXIT=$($p.ExitCode)"
 return $p.ExitCode
}
$vs='C:\Program Files\Microsoft Visual Studio\18\Community'
Import-Module (Join-Path $vs 'Common7\Tools\Microsoft.VisualStudio.DevShell.dll')
Enter-VsDevShell -VsInstallPath $vs -SkipAutomaticLocation -DevCmdArguments '-arch=x64 -host_arch=x64' | Out-Null
$fxc='C:\Program Files (x86)\Windows Kits\10\bin\10.0.26100.0\x64\fxc.exe'
$cs=Join-Path $root 'CommunityShaders'
$baseline=Join-Path $cs 'build\ALL\mesh-20261114\baseline\CommunityShaders'
foreach($pair in @(@('current',$cs),@('baseline',$baseline))){
 $dest=Join-Path $out "sources\$($pair[0])"
 New-Item -ItemType Directory "$dest\GPUParticles" -Force | Out-Null
 Copy-Item "$($pair[1])\features\GPUParticles\Shaders\GPUParticles\*" "$dest\GPUParticles" -Recurse
 Copy-Item "$($pair[1])\package\Shaders\Common" "$dest\Common" -Recurse
}
$feature="$out\sources\current"
$aio=Join-Path $cs 'build\ALL\aio\Shaders'
Copy-Item "$PSScriptRoot\mesh_legacy_pixel*","$PSScriptRoot\mesh_render_probe.cpp",$MyInvocation.MyCommand.Path "$out\sources"
Get-ChildItem "$out\sources" -Recurse -File | Get-FileHash -Algorithm SHA256 | Select-Object Path,Hash | Export-Csv "$out\source_sha256.csv" -NoTypeInformation -Encoding UTF8
function Compile([string]$Source,[string]$Profile,[string[]]$Defines,[string]$Include,[string]$Stem){
 # Resolve the shared light helper from current source, not an older packaged AIO.
 $lightFix=Join-Path $cs 'features\Light Limit Fix\Shaders'
 $args=@('/nologo','/O3','/T',$Profile,'/E','main','/I',('"'+$Include+'"'),'/I',('"'+$lightFix+'"'),'/I',('"'+$aio+'"'),'/Fo',('"'+$out+'\'+$Stem+'.bin"'))
 foreach($d in $Defines){$args+=@('/D',$d)}
 $args+=('"'+$Source+'"')
 $code=Native $fxc $args ($Stem+'-compile')
 if($code -ne 0){throw "FXC failed $Stem"}
}
for($i=0;$i -lt 4;$i++){
 $defs=@('PSHADER=1');$vd=@()
 if($i -band 2){$defs+='GPUPARTICLES_RIBBON_RENDER=1';$vd+='GPUPARTICLES_RIBBON_RENDER=1'}
 # Historical oracle only: compare both archived defines against one current shader.
 $oldDefs=$defs
 if($i -band 1){$oldDefs+=@('GPUPARTICLES_PREMULTIPLIED=1')}
 Compile "$out\sources\baseline\GPUParticles\RenderPS.hlsl" 'ps_5_0' $oldDefs "$out\sources\baseline" "baseline-$i"
 if(-not ($i -band 1)){
  Compile "$feature\GPUParticles\MeshRenderPS.hlsl" 'ps_5_0' $defs $feature "mesh-$i"
  Compile "$PSScriptRoot\mesh_legacy_pixel_fixture.hlsl" 'vs_5_0' $vd $feature "fixture-$i"
 }
}
$code=Native (Get-Command cl.exe).Source @('/nologo','/std:c++20','/EHsc','/O2','/fp:precise',('"'+$PSScriptRoot+'\mesh_legacy_pixel_probe.cpp"'),('/Fe:"'+$out+'\mesh_legacy_pixel_probe.exe"'),'/link','d3d11.lib','d3dcompiler.lib') 'host-compile'
if($code -ne 0){throw 'Host compile failed'}
$code=Native "$out\mesh_legacy_pixel_probe.exe" @(('"'+$out+'"')) 'production'
if($code -ne 0){throw 'Actual baseline/Mesh legacy pixel comparison failed'}
# Negative control: corrupt the real adapter's tint, without replacing the shader path.
$path="$feature\GPUParticles\MeshRenderPS.hlsl"
$text=[IO.File]::ReadAllText($path)
$from='result.color=value.color;'
if(-not $text.Contains($from)){throw 'Mutation target absent'}
$mutantPath=Join-Path $out 'mutant-MeshRenderPS.hlsl'
[IO.File]::WriteAllText($mutantPath,$text.Replace($from,'result.color=value.color*2;'),$utf8)
Compile $mutantPath 'ps_5_0' @('PSHADER=1') $feature 'mutant-ps'
$mutant=Native "$out\mesh_legacy_pixel_probe.exe" @(('"'+$out+'"'),'mutant') 'mutant-tint'
if($mutant -eq 0){throw 'Compiled adapter mutation escaped original pixel assertions'}
Get-ChildItem $out -Recurse -File | Where-Object {$_.Name -ne 'artifact_sha256.csv'} | Get-FileHash -Algorithm SHA256 | Select-Object Path,Hash | Export-Csv "$out\artifact_sha256.csv" -NoTypeInformation -Encoding UTF8
Write-Host 'MESH_LEGACY_PIXEL=PASS; compiled tint mutation rejected; no main/game acceptance claimed'
