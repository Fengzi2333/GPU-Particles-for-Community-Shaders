param([switch]$ExpectRed,[switch]$SkipNegative,[ValidateSet('','staleRestore','neutralRepeatedMap')][string]$FixRed='')
$ErrorActionPreference='Stop'
$dir=Split-Path -Parent $MyInvocation.MyCommand.Path
$cs=(Resolve-Path "$dir\..\..\CommunityShaders").Path
. "$dir\legacy_regression_paths.ps1"
$build=Resolve-LegacyRegressionBuildDirectory "$cs\build\ALL\l4-consumption\task-1-tests"
New-Item -ItemType Directory -Force $build,"$build\GPUParticles" | Out-Null
$encoding=New-Object Text.UTF8Encoding($false)
# Reuse actual B extraction and actual Util compiler factory without executing its suite.
$setup=[IO.File]::ReadAllText("$dir\run_transmittance_production_probe.ps1")
$setup=$setup.Substring($setup.IndexOf('# Generate the same actual Task1 host'))
$setup=$setup.Substring(0,$setup.IndexOf('& powershell.exe -NoProfile'))
$setup=$setup.Replace('l4-production-tests','l4-consumption\task-1-tests')
. ([scriptblock]::Create($setup))
if($ExpectRed){
 Add-Type -AssemblyName System.IO.Compression.FileSystem
 $zip=[IO.Compression.ZipFile]::OpenRead("$cs\build\ALL\l4-consumption\baseline-1-17-0-before-stage-c.zip")
 try{foreach($name in @('GPUParticles.cpp','GPUParticles.h')){[IO.Compression.ZipFileExtensions]::ExtractToFile($zip.GetEntry("CommunityShaders/src/Features/$name"),"$build\task-1-baseline-$name",$true)}}finally{$zip.Dispose()}
 $text=[IO.File]::ReadAllText("$build\task-1-baseline-GPUParticles.cpp")
 $physical=(SliceText $text 'void GPUParticles::BuildEmitterRenderData()' 'bool GPUParticles::ResolveCameraMatrices(')+(SliceText $text 'void GPUParticles::InvalidateTransmittance()' 'void GPUParticles::EarlyPrepass()')+(SliceText $text 'void GPUParticles::ClearShaderCache()' 'void GPUParticles::DataLoaded()')
 [IO.File]::WriteAllText("$build\inputs_physical_under_test.h",$physical,$encoding)
 $red=@'
#include "task-1-production-helpers.h"
int main(){try{Ptr<ID3D11Device>d;Ptr<ID3D11DeviceContext>c;HR(D3D11CreateDevice(nullptr,D3D_DRIVER_TYPE_WARP,nullptr,D3D11_CREATE_DEVICE_DEBUG,nullptr,0,D3D11_SDK_VERSION,&d,nullptr,&c));globals::d3d::device=d.get();globals::d3d::context=c.get();Asset();Scene scene;GPUParticles p;Setup(p);p.RequestTransmittance(Mode::Off);p.settings.DirectionalTransmittance=true;Next();scene.Upload();p.EarlyPrepass();Check(Ready(p,true),"exact B Early core succeeds");Check(bool(p.QueryTransmittance(globals::state->frameCount)),"total On diagnostic Off must publish root field");return 0;}catch(const std::exception& e){std::cout<<"FAIL: "<<e.what()<<'\n';return 1;}}
'@
 [IO.File]::WriteAllText("$build\task-1-red.cpp",$red,$encoding)
 [IO.File]::WriteAllText("$build\task-1-production-helpers.h",[IO.File]::ReadAllText("$dir\transmittance_production_probe.cpp").Replace('int main(', 'int production_probe_main('),$encoding)
 $runner=$runner.Replace('"$dir\transmittance_production_probe.cpp"','"$build\task-1-red.cpp"').Replace('[IO.File]::ReadAllText("$cs\src\Features\GPUParticles.cpp")','[IO.File]::ReadAllText("$build\task-1-baseline-GPUParticles.cpp")').Replace('[IO.File]::ReadAllText("$cs\src\Features\GPUParticles.h")','[IO.File]::ReadAllText("$build\task-1-baseline-GPUParticles.h")')
 [IO.File]::WriteAllText("$build\task-1-red-runner.ps1",$runner,$encoding)
 $log="$cs\build\ALL\l4-consumption\task-1-red.log"
 $process=Start-Process powershell.exe -ArgumentList "-NoProfile -ExecutionPolicy Bypass -File `"$build\task-1-red-runner.ps1`"" -NoNewWindow -Wait -PassThru -RedirectStandardOutput $log -RedirectStandardError "$log.stderr"
 $output=[IO.File]::ReadAllText($log);Write-Output $output
 if($process.ExitCode -eq 0 -or $output -notmatch 'FAIL: total On diagnostic Off must publish root field' -or $output -match 'error C[0-9]+'){throw 'RED did not compile then fail designated behavior'}
 Write-Output 'TRANSMITTANCE_CONSUMER_BASELINE_RED=PASS';exit 0
}
$round0=@{}
if($FixRed){
 Add-Type -AssemblyName System.IO.Compression.FileSystem
 $zip=[IO.Compression.ZipFile]::OpenRead("$cs\build\ALL\l4-consumption\task-1-review-round0.zip")
 try{foreach($name in @('CommunityShaders/src/Features/GPUParticles.cpp','CommunityShaders/src/Features/GPUParticlesTransmittanceConsumer.h','CommunityShaders/src/Hooks.cpp')){$reader=New-Object IO.StreamReader($zip.GetEntry($name).Open());try{$round0[$name]=$reader.ReadToEnd()}finally{$reader.Dispose()}}}finally{$zip.Dispose()}
 $text=$round0['CommunityShaders/src/Features/GPUParticles.cpp']
 $physical=(SliceText $text 'void GPUParticles::BuildEmitterRenderData()' 'bool GPUParticles::ResolveCameraMatrices(')+(SliceText $text 'void GPUParticles::InvalidateTransmittance()' 'void GPUParticles::EarlyPrepass()')+(SliceText $text 'void GPUParticles::ClearShaderCache()' 'void GPUParticles::DataLoaded()')
 [IO.File]::WriteAllText("$build\inputs_physical_under_test.h",$physical,$encoding)
}
$hostText=[IO.File]::ReadAllText("$build\particle_frame_inputs_host.cpp")
$settingsTypes=''
foreach($name in @('DepthFunc','SoftParticleUV','DebugProjectionMode','CameraOriginSource','MatrixSource','NodeSource','AttachAnchor')){
 $a=$header.IndexOf("enum class $name");$b=$header.IndexOf('};',$a);if($a -lt 0 -or $b -lt $a){throw "Missing enum $name"};$settingsTypes+=$header.Substring($a,$b+2-$a)+"`n"
}
foreach($name in @('NodeAttachmentSpec','Settings')){
 $a=$header.IndexOf("struct $name`r`n");$b=$header.IndexOf('};',$a);if($a -lt 0 -or $b -lt $a){throw "Missing real settings $name"};$settingsTypes+=$header.Substring($a,$b+2-$a)+"`n"
}
$a=$header.IndexOf('static constexpr uint32_t kDefaultParticleCapacity');$b=$header.IndexOf(';',$a)
$settingsTypes+=$header.Substring($a,$b+1-$a)+"`nSettings settings;void LoadSettings(json&);void SaveSettings(json&);void RestoreDefaultSettings();void Reset();void ApplyAttachments(){};"
$hostText="#include <nlohmann/json.hpp>`nusing json=nlohmann::json;`n"+$hostText
$hostText=$hostText.Replace('struct {bool Enabled=true;float Scale=2;bool UseTextureColor=true;bool DirectionalTransmittance=false,FollowPlayer=false;}settings;',$settingsTypes)
$serialization=SliceText $text 'NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(' "`r`nnamespace"
$serialization+=SliceText $text 'void GPUParticles::LoadSettings(json&' '/**' # actual Load/Save/Restore bodies
$serialization+=SliceText $text 'void GPUParticles::Reset()' 'void GPUParticles::ClearShaderCache()'
$hooks=if($FixRed){$round0['CommunityShaders/src/Hooks.cpp']}else{[IO.File]::ReadAllText("$cs\src\Hooks.cpp")}
$a=$hooks.IndexOf('struct Renderer_DispatchCSShader');$a=$hooks.IndexOf('GPUParticlesTransmittance::ConsumerBindings consumerBindings', $a);$b=$hooks.IndexOf('func(renderer, shader, threadGroupCountX, threadGroupCountY, threadGroupCountZ);',$a)+'func(renderer, shader, threadGroupCountX, threadGroupCountY, threadGroupCountZ);'.Length
if($a -lt 0 -or $b -le $a){throw 'Missing actual compute consumption tail'}
$integration="`nnamespace globals::features {inline GPUParticles gpuParticles;}`nvoid ProbeEngineDispatch(void(*func)(void*,void*,uint32_t,uint32_t,uint32_t)){void* renderer=nullptr;void* shader=nullptr;uint32_t threadGroupCountX=1,threadGroupCountY=1,threadGroupCountZ=1;"+$hooks.Substring($a,$b-$a)+"}`n"
$hostText=$hostText.Replace('static std::unique_ptr<Buffer> MakeBuffer',$serialization+$integration+"`nstatic std::unique_ptr<Buffer> MakeBuffer")
$runner=$runner.Replace('/I "$build"','/I "$build" /I "$cs\build\ALL\vcpkg_installed\x64-windows-static-md-release\include"')
Copy-Item "$dir\transmittance_consumer_probe.hlsl" "$build\transmittance_consumer_probe.hlsl" -Force
Copy-Item "$cs\package\Shaders\Common\GPUParticlesTransmittance.hlsli" "$build\Common\GPUParticlesTransmittance.hlsli" -Force
$consumer=if($FixRed){$round0['CommunityShaders/src/Features/GPUParticlesTransmittanceConsumer.h']}else{[IO.File]::ReadAllText("$cs\src\Features\GPUParticlesTransmittanceConsumer.h")}
$consumer=$consumer.Replace('class Consumer','struct Consumer')
# Instrument only the actual Map call (still executes real WARP Map), no replacement upload implementation.
$consumer=$consumer.Replace('namespace GPUParticlesTransmittance',"inline unsigned consumerMapCalls=0;inline bool consumerPrepareFailure=false;`nnamespace GPUParticlesTransmittance")
$consumer=$consumer.Replace('description.ByteWidth = sizeof(ConsumerConstants);','description.ByteWidth = consumerPrepareFailure ? 321u : UINT(sizeof(ConsumerConstants));')
$consumer=$consumer.Replace('context->Map(buffer.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped)','(++consumerMapCalls, context->Map(buffer.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped))')
[IO.File]::WriteAllText("$build\GPUParticlesTransmittanceConsumer.h",$consumer,$encoding)
[IO.File]::WriteAllText("$build\particle_frame_inputs_host.cpp",$hostText,$encoding)
[IO.File]::WriteAllText("$build\task-1-production-helpers.h",[IO.File]::ReadAllText("$dir\transmittance_production_probe.cpp").Replace('int main(', 'int production_probe_main('),$encoding)
$runner=$runner.Replace('"$dir\transmittance_production_probe.cpp"','"$dir\transmittance_consumer_probe.cpp"')
[IO.File]::WriteAllText("$build\run-consumer-extracted.ps1",$runner,$encoding)
$legacyLogRoot=Resolve-LegacyRegressionBuildDirectory "$cs\build\ALL\l4-consumption"
New-Item -ItemType Directory -Force $legacyLogRoot | Out-Null
$log=if($FixRed){"$legacyLogRoot\task-1-fix-round1-red-$FixRed.log"}else{"$legacyLogRoot\task-1-green.log"}
$env:L4_FIX_RED=$FixRed
$process=Start-Process powershell.exe -ArgumentList "-NoProfile -ExecutionPolicy Bypass -File `"$build\run-consumer-extracted.ps1`"" -NoNewWindow -Wait -PassThru -RedirectStandardOutput $log -RedirectStandardError "$log.stderr"
Write-Output ([IO.File]::ReadAllText($log))
$env:L4_FIX_RED=$null
if($FixRed){
 $expected=if($FixRed -eq 'staleRestore'){'stale own authorization must not restore after revoke'}else{'same publication valid neutral valid does not Map'}
 $output=[IO.File]::ReadAllText($log)
 if($process.ExitCode -eq 0 -or $output -notmatch [regex]::Escape("FAIL: $expected") -or $output -match 'error C[0-9]+'){throw "Round0 $FixRed did not compile then fail designated assertion"}
 Write-Output "FIX_ROUND1_RED_${FixRed}=PASS";exit 0
}
if($process.ExitCode -ne 0){throw 'Consumer executable failed'}
Write-Output 'TRANSMITTANCE_CONSUMER_GREEN=PASS'
if(!$SkipNegative){
 $paths=@("$build\GPUParticlesTransmittanceConsumer.h","$build\inputs_physical_under_test.h","$build\Common\GPUParticlesTransmittance.hlsli","$build\Common\GPUParticlesTransmittanceQuery.hlsli")
 $original=@{};foreach($path in $paths){$original[$path]=[IO.File]::ReadAllText($path)}
 try{
  foreach($mode in @('scene','slots','repeat','frame','projection','cap','menu','staleRestore','neutralRepeatedMap')){
   foreach($path in $paths){[IO.File]::WriteAllText($path,$original[$path],$encoding)}
   switch($mode){
    'scene' {$path=$paths[0];$value=$original[$path].Replace('!sceneEnabled || !field || failed','((void)sceneEnabled, false) || !field || failed');$expected='invalid public query is neutral and direct-light equivalent'}
    'slots' {$path=$paths[0];$value=$original[$path].Replace('c->PSSetShaderResources(126, 1, &view)','c->PSSetShaderResources(125, 1, &view)');$expected='all three reserved slots match strict authorization'}
    'repeat' {$path=$paths[0];$value=$original[$path].Replace('if (!uploadValid ||','if (true || !uploadValid ||');$expected='repeat identity does not Map'}
    'frame' {$path=$paths[1];$value=$original[$path].Replace('frame != globals::state->frameCount','((void)frame, false)');$expected='root rejects old global frame'}
    'projection' {$path=$paths[2];$value=$original[$path].Replace('mul(GPUParticlesTransmittanceProjection[cascade], float4(positionAbsoluteWS, 1))','mul(float4(positionAbsoluteWS, 1), GPUParticlesTransmittanceProjection[cascade])');$expected='public absolute-world T1/.5/.25 front back and fractional depth'}
    'cap' {$path=$paths[3];$value=$original[$path].Replace('80.0f','40.0f');$expected='cap80 keeps finite positive lower bound'}
    'menu' {$path=$paths[1];$value=$original[$path].Replace('!globals::state->IsFullScreenMenuOpen()','true');$expected='all three reserved slots match strict authorization'}
    'staleRestore' {$path=$paths[0];$value=$original[$path].Replace('guard->DiscardOwned();','(void)guard;');$expected='stale own authorization must not restore after revoke'}
    'neutralRepeatedMap' {$path=$paths[0];$value=$original[$path].Replace('if (!sceneEnabled || !field || failed) { Unbind(context); return; }','if (!sceneEnabled || !field || failed) { Invalidate(context); return; }');$expected='same publication valid neutral valid does not Map'}
   }
   if($value -eq $original[$path]){throw "Missing mutant anchor $mode"}
   [IO.File]::WriteAllText($path,$value,$encoding)
   $log="$legacyLogRoot\task-1-negative-$mode.log"
   $process=Start-Process powershell.exe -ArgumentList "-NoProfile -ExecutionPolicy Bypass -File `"$build\run-consumer-extracted.ps1`"" -NoNewWindow -Wait -PassThru -RedirectStandardOutput $log -RedirectStandardError "$log.stderr"
   $output=[IO.File]::ReadAllText($log)
   if($process.ExitCode -eq 0 -or $output -notmatch [regex]::Escape("FAIL: $expected") -or $output -match 'error C[0-9]+|error X[0-9]+'){throw "Mutant $mode did not compile then hit designated assertion"}
   Write-Output "CONSUMER_NEGATIVE_${mode}=PASS (compiled; rejected by $expected)"
  }
 }finally{foreach($path in $paths){[IO.File]::WriteAllText($path,$original[$path],$encoding)}}
}

