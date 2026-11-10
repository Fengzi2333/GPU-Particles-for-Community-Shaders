param([switch]$ExpectRed,[switch]$SkipNegative)
$ErrorActionPreference='Stop'
$dir=Split-Path -Parent $MyInvocation.MyCommand.Path
$root=(Resolve-Path "$dir\..\..").Path
$cs="$root\CommunityShaders"
$build="$cs\build\ALL\l4-filtering\filter-probe"
New-Item -ItemType Directory -Force $build | Out-Null
$encoding=New-Object Text.UTF8Encoding($false)
$vs='C:\Program Files\Microsoft Visual Studio\18\Community'
Import-Module "$vs\Common7\Tools\Microsoft.VisualStudio.DevShell.dll"
Enter-VsDevShell -VsInstallPath $vs -SkipAutomaticLocation -DevCmdArguments '-arch=x64 -host_arch=x64' | Out-Null
Push-Location $build
try {
 & cl.exe /nologo /EHsc /std:c++20 /W4 /WX "$dir\transmittance_filter_probe.cpp" /Fe:filter-probe.exe /Fo:filter-probe.obj /link d3d11.lib d3dcompiler.lib
 if($LASTEXITCODE -ne 0){throw 'Filter C++ compilation failed'}
 Write-Output 'HOST_COMPILE_EXIT=0'
 Add-Type -AssemblyName System.IO.Compression.FileSystem
 $zip=[IO.Compression.ZipFile]::OpenRead("$cs\build\ALL\l4-filtering\baseline-1-18-0-before-filtering.zip")
 try{$reader=New-Object IO.StreamReader($zip.GetEntry('CommunityShaders/package/Shaders/Common/GPUParticlesTransmittanceQuery.hlsli').Open());try{$baseline=$reader.ReadToEnd()}finally{$reader.Dispose()}}finally{$zip.Dispose()}
 function RunCase([string]$name,[string]$source,[string]$expected){
  $private="$build\$name";New-Item -ItemType Directory -Force "$private\Common"|Out-Null
  if($source){[IO.File]::WriteAllText("$private\Common\GPUParticlesTransmittanceQuery.hlsli",$source,$encoding)}
  $output=& "$build\filter-probe.exe" "$dir\transmittance_filter_probe.hlsl" $private "$cs\package\Shaders" "$private\outputs.csv"
  $status=$LASTEXITCODE;$output | Tee-Object -FilePath "$private\execution.log" | Write-Output
  if(($output -join "`n") -notmatch 'COMPILE_EXIT=0'){throw "$name did not compile all shader profiles"}
  if($expected){if($status -ne 1 -or ($output -join "`n") -notmatch [regex]::Escape("FAIL: $expected")){throw "$name did not fail designated behavioral assertion"}}
  elseif($status -ne 0){throw "$name GREEN failed"}
  Write-Output "FILTER_${name}=PASS actual_execution_exit=$status"
 }
 if($ExpectRed){RunCase 'baseline-red' $baseline 'bilinear T oracle';exit 0}
 RunCase 'green' '' ''
 if(!$SkipNegative){
  $normal=[IO.File]::ReadAllText("$cs\package\Shaders\Common\GPUParticlesTransmittanceQuery.hlsli")
  RunCase 'negative-nearest' $baseline 'bilinear T oracle'
  $tau=$normal.Replace('return exp(-80.0f);','return 80.0f;').Replace('return saturate(exp(-scaled * 281474976710656.0f));','return min(80.0f, scaled * 281474976710656.0f);').Replace('return lerp(lerp(t00, t10, blend.x), lerp(t01, t11, blend.x), blend.y);','return exp(-lerp(lerp(t00, t10, blend.x), lerp(t01, t11, blend.x), blend.y));')
  if($tau -eq $normal){throw 'Missing tau mutation anchor'}
  RunCase 'negative-tau' $tau 'bilinear T oracle'
  $offset=$normal.Replace('uvDepth.xy * configuration.xy - 0.5f','uvDepth.xy * configuration.xy')
  if($offset -eq $normal){throw 'Missing offset mutation anchor'}
  RunCase 'negative-offset' $offset 'bilinear T oracle'
  $outside=$normal.Replace('any(uvDepth < 0) || any(uvDepth > 1) ||','').Replace('uint width, height, slices;','uvDepth = saturate(uvDepth);'+"`n uint width, height, slices;")
  if($outside -eq $normal){throw 'Missing coverage mutation anchor'}
  RunCase 'negative-outside' $outside 'outside coverage neutral'
 }
 Write-Output 'TRANSMITTANCE_FILTER_GREEN=PASS'
} finally {Pop-Location}
