param([Parameter(Mandatory=$true)][ValidatePattern('\A[A-Za-z0-9][A-Za-z0-9_-]{0,63}\z')][string]$Label,[switch]$ExpectFailure)
$ErrorActionPreference='Stop'
$root=(Resolve-Path (Join-Path $PSScriptRoot '..\..')).Path
$out=Join-Path $root "CommunityShaders\build\ALL\mesh-20261114\integration01\$Label"
if(Test-Path -LiteralPath $out){throw 'Refusing existing evidence run'}
New-Item -ItemType Directory -Path $out -ErrorAction Stop | Out-Null
$utf8=New-Object Text.UTF8Encoding($false)
$cpp=Join-Path $root 'CommunityShaders\src\Features\GPUParticles.cpp'
$integration=Join-Path $root 'CommunityShaders\src\Features\GPUParticlesMeshIntegration.h'
$paths=@($cpp,$integration,(Join-Path $root 'CommunityShaders\src\Features\GPUParticlesMeshMainRuntime.h'),(Join-Path $root 'CommunityShaders\src\Features\GPUParticlesMeshIntegrationSort.h'),(Join-Path $root 'CommunityShaders\src\Features\GPUParticles.h'),(Join-Path $PSScriptRoot 'mesh_integration_probe_sort.cpp'),$MyInvocation.MyCommand.Path)
$paths+=@('CommunityShaders\src\Buffer.h','CommunityShaders\src\Features\GPUParticlesRibbonBindings.h','CommunityShaders\src\Utils\D3D11ScopedBindings.h','tools\gpuparticles-regression\mesh_render_probe.cpp') | ForEach-Object{Join-Path $root $_}
$paths+=@(Get-ChildItem -LiteralPath (Join-Path $root 'CommunityShaders\features\GPUParticles\Shaders\GPUParticles') -File | ForEach-Object{$_.FullName})
function Snapshot([string]$Name){$value=(($paths | Sort-Object -Unique | ForEach-Object{"$((Get-FileHash -Algorithm SHA256 -LiteralPath $_).Hash)  $_"}) -join "`n")+"`n";[IO.File]::WriteAllText("$out\$Name.sha256.txt",$value,$utf8);return $value}
$before=Snapshot 'sources-before'
function Extract([string]$Text,[string]$Name){
 $match=[regex]::Match($Text,'(?m)^(?:void|bool|ID3D11Buffer\*) GPUParticles::'+$Name+'\([^\r\n]*\)(?: const)?\r?\n\{')
 if(!$match.Success){throw "Production method missing: $Name"}
 $start=$Text.IndexOf('{',$match.Index);$depth=0
 for($i=$start;$i -lt $Text.Length;++$i){if($Text[$i] -eq '{'){++$depth};if($Text[$i] -eq '}'){--$depth;if(!$depth){return $Text.Substring($match.Index,$i-$match.Index+1)}}}
 throw "Unbalanced production method: $Name"
}
$source=[IO.File]::ReadAllText($cpp);$mesh=[IO.File]::ReadAllText($integration)
[IO.File]::WriteAllText("$out\production-cpp.txt",$source,$utf8)
$header=[IO.File]::ReadAllText((Join-Path $root 'CommunityShaders\src\Features\GPUParticles.h'))
$enums=foreach($name in @('RenderMode','BlendMode','DepthTest')){
 $match=[regex]::Match($header,'(?s)enum class '+$name+'\s*\{.*?\};')
 if(!$match.Success){throw "Production enum missing: $name"};$match.Value
}
[IO.File]::WriteAllText("$out\extracted-sort-modes.h",($enums -join "`n"),$utf8)
$start=$source.IndexOf('const std::string blendMode = GetIniString(ini, "Emitter", "BlendMode", "Additive");')
$end=$source.IndexOf('if (parsed.renderMode == RenderMode::Mesh) {',$start)
if($start -lt 0 -or $end -le $start){throw 'Production mode extraction boundary changed'}
[IO.File]::WriteAllText("$out\extracted-sort-ini.inl",$source.Substring($start,$end-$start),$utf8)
$methods=(Extract $source 'EmitterOccluded')+"`n"+(Extract $source 'BuildRenderGroups')+"`n"+(Extract $source 'SortRenderGroup')+"`n"+(Extract $source 'CreateSortResources')+"`n"
$hasPackets=$mesh.Contains('bool GPUParticles::PrepareMeshSortPackets()')
if($hasPackets){foreach($method in @('PrepareMeshSortPackets','MeshSortEmitterCB','MeshSortRibbonOutputCB','PrepareMeshGroups')){$methods+=(Extract $mesh $method)+"`n"}}
[IO.File]::WriteAllText("$out\extracted-sort.h",$methods,$utf8)
$vs='C:\Program Files\Microsoft Visual Studio\18\Community'
Import-Module (Join-Path $vs 'Common7\Tools\Microsoft.VisualStudio.DevShell.dll')
Enter-VsDevShell -VsInstallPath $vs -SkipAutomaticLocation -DevCmdArguments '-arch=x64 -host_arch=x64' | Out-Null
function Native([string]$Executable,[string[]]$Arguments,[string]$Stage){
 $quoted=($Arguments | ForEach-Object{'"'+[regex]::Replace([regex]::Replace($_,'(\\*)"','$1$1\"'),'(\\+)$','$1$1')+'"'}) -join ' '
 [IO.File]::WriteAllText("$out\$Stage.command.txt",$Executable+"`n"+($Arguments -join "`n"),$utf8)
 $p=Start-Process -FilePath $Executable -ArgumentList $quoted -WorkingDirectory $out -NoNewWindow -Wait -PassThru -RedirectStandardOutput "$out\$Stage.stdout.log" -RedirectStandardError "$out\$Stage.stderr.log"
 [IO.File]::AppendAllText("$out\native-exits.log","$Stage=$($p.ExitCode)`n",$utf8)
 Write-Host "$Stage=$($p.ExitCode)";return $p.ExitCode
}
try{
 $fxc='C:\Program Files (x86)\Windows Kits\10\bin\10.0.26100.0\x64\fxc.exe'
 $feature=Join-Path $root 'CommunityShaders\features\GPUParticles\Shaders';$common=Join-Path $root 'CommunityShaders\package\Shaders'
 foreach($stage in @('SortBuildCS','SortHistogramCS','SortScanCS','SortScatterCS','RibbonSortBuildCS')){
  $code=Native $fxc @('/nologo','/T','cs_5_0','/E','main','/I',$feature,'/I',$common,'/Fo',"$out\$stage.bin","$feature\GPUParticles\$stage.hlsl") $stage
  if($code -ne 0){throw "$stage compile failed"}
 }
 $arguments=@('/nologo','/std:c++latest','/EHsc','/O2','/DNOMINMAX','/I',$out,"$PSScriptRoot\mesh_integration_probe_sort.cpp","/Fe:$out\sort-probe.exe",'/link','d3d11.lib','d3dcompiler.lib')
 if($hasPackets){$arguments=@('/DGP_MESH_PACKET_PROBE')+$arguments}
 $code=Native (Get-Command cl.exe).Source $arguments 'compile'
 if($code -ne 0){throw 'Actual-method host compilation failed'}
 $code=Native "$out\sort-probe.exe" @($out) 'probe'
 if($ExpectFailure){if($code -ne 2 -or !([IO.File]::ReadAllText("$out\probe.stderr.log").Contains('real production sort must contain'))){throw 'Expected behavior red was not observed'};Write-Output 'EXPECTED_PRODUCTION_SORT_RED=1'}
 elseif($code -ne 0){throw 'Production sort behavior failed'}
 else{Write-Output ([IO.File]::ReadAllText("$out\probe.stdout.log"))}
}finally{$after=Snapshot 'sources-after';if($before -cne $after){throw 'Source drift invalidates evidence'}}
Write-Output "MESH_SORT_EVIDENCE=$out"
