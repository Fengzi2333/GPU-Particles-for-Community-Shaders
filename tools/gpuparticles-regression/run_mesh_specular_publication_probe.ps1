param([Parameter(Mandatory=$true)][string]$Run)
$ErrorActionPreference='Stop'
$root=(Resolve-Path (Join-Path $PSScriptRoot '..\..')).Path
if($Run -notmatch '^[A-Za-z0-9_-]+$'){throw 'New simple run name required'}
$out=Join-Path $root "CommunityShaders\build\ALL\mesh-20261114\specular-publication01\$Run"
if(Test-Path -LiteralPath $out){throw 'Refusing evidence overwrite'}
New-Item -ItemType Directory -Path $out | Out-Null
function Native([string]$Program,[string[]]$Arguments,[string]$Name){
 $ErrorActionPreference='Continue'
 & $Program @Arguments 2>&1 | ForEach-Object { $line=$_.ToString();Write-Host $line;Add-Content -LiteralPath "$out\$Name.txt" -Value $line -Encoding UTF8 }
 $code=$LASTEXITCODE
 $ErrorActionPreference='Stop'
 Set-Content -LiteralPath "$out\$Name.exit.txt" -Value $code -Encoding UTF8
 return $code
}
$code=Native 'python' @("$PSScriptRoot\mesh_specular_publication_probe_extract.py",$root,$out) 'extract'
if($code -ne 0){throw 'Production source extraction/protection failed'}
$vs='C:\Program Files\Microsoft Visual Studio\18\Community'
Import-Module (Join-Path $vs 'Common7\Tools\Microsoft.VisualStudio.DevShell.dll')
Enter-VsDevShell -VsInstallPath $vs -SkipAutomaticLocation -DevCmdArguments '-arch=x64 -host_arch=x64' | Out-Null
$features=Join-Path $root 'CommunityShaders\src\Features'
foreach($variant in @('production','negative')){
 $args=@('/nologo','/std:c++latest','/EHsc','/O2','/fp:precise',"/I$out")
 if($variant -eq 'negative'){$args+=@("/I$out\negative")}
 $args+=@("/I$features","$PSScriptRoot\mesh_specular_publication_probe.cpp","/Fo$out\$variant.obj","/Fe$out\$variant.exe",'/link','d3d11.lib','dxgi.lib')
 $code=Native 'cl.exe' $args "$variant-compile"
 if($code -ne 0){throw "$variant host compile failed"}
 $code=Native "$out\$variant.exe" @() "$variant-run"
 if($variant -eq 'production' -and $code -ne 0){throw 'Production metadata/control-flow assertions failed'}
 if($variant -eq 'negative' -and $code -ne 2){throw 'Compiled weakened mip gate escaped original assertions'}
}
$fxc='C:\Program Files (x86)\Windows Kits\10\bin\10.0.26100.0\x64\fxc.exe'
$common=Join-Path $root 'CommunityShaders\package\Shaders'
$shader=Join-Path $root 'CommunityShaders\features\Dynamic Cubemaps\Shaders'
$freeze=Join-Path $root 'CommunityShaders\build\ALL\mesh-20261114\specular-publication01\freeze01'
foreach($stage in @('SpecularIrradianceCS','BC6HEncodeCS','UpdateCubemapCS','InferCubemapCS')){
 $permutations=if($stage -in @('UpdateCubemapCS','InferCubemapCS')){@('base','REFLECTIONS','FAKEREFLECTIONS')}else{@('base')}
 foreach($permutation in $permutations){
 $name="$stage-$permutation"
 foreach($version in @('baseline','current')){
  $input=if($version -eq 'baseline'){Join-Path $freeze "$stage.hlsl"}else{Join-Path $shader "DynamicCubemaps\$stage.hlsl"}
  if($version -eq 'current' -and (Get-FileHash -LiteralPath $input).Hash -ne (Get-FileHash -LiteralPath "$freeze\$stage.hlsl").Hash){throw 'Producer shader source changed'}
  $arguments=@('/nologo','/T','cs_5_0','/E','main','/D','CSHADER=1','/I',$common,'/I',$shader,'/Fo',"$out\$version-$name.bin",$input)
  if($permutation -ne 'base'){$arguments+=@('/D',"$permutation=1")}
  $code=Native $fxc $arguments "$version-$name-compile"
  if($code -ne 0){throw 'Producer shader compile failed'}
 }
 if((Get-FileHash "$out\baseline-$name.bin").Hash -ne (Get-FileHash "$out\current-$name.bin").Hash){throw 'Producer DXBC changed'}
 Add-Content -LiteralPath "$out\protection.txt" -Encoding UTF8 -Value "$name DXBC_IDENTICAL $((Get-FileHash "$out\current-$name.bin").Hash)"
 }
}
Copy-Item -LiteralPath $MyInvocation.MyCommand.Path -Destination "$out\sources\run_mesh_specular_publication_probe.ps1"
$ErrorActionPreference='Stop'
$artifacts=@(Get-ChildItem -LiteralPath $out -File | Where-Object { $_.Name -ne 'artifact_sha256.csv' })
$artifacts | Get-FileHash -Algorithm SHA256 | Export-Csv "$out\artifact_sha256.csv" -NoTypeInformation -Encoding UTF8
Write-Host "SPECULAR_PUBLICATION_SUITE=PASS $out"
