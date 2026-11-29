param([switch]$ExpectRed,[switch]$SkipNegative)
$ErrorActionPreference='Stop'
$dir=Split-Path -Parent $MyInvocation.MyCommand.Path
$cs=(Resolve-Path "$dir\..\..\CommunityShaders").Path
. "$dir\legacy_regression_paths.ps1"
$build=Resolve-LegacyRegressionBuildDirectory "$cs\build\ALL\l4-production-tests"
New-Item -ItemType Directory -Force $build | Out-Null
$legacyLogRoot=Resolve-LegacyRegressionBuildDirectory "$cs\build\ALL\l4-production"
New-Item -ItemType Directory -Force $legacyLogRoot | Out-Null
$encoding=New-Object Text.UTF8Encoding($false)
if($ExpectRed){
 $build="$build\baseline-red"
 New-Item -ItemType Directory -Force $build|Out-Null
 $redInputs="$cs\build\ALL\l4-production\task1-red-input-artifacts"
 if(!(Test-Path "$redInputs\particle_frame_under_test.h")){
  New-Item -ItemType Directory -Force $redInputs|Out-Null
  Copy-Item "$cs\build\ALL\l4-input-tests\*" $redInputs -Recurse -Force
 }
 # Reuse Task1's executed extraction artifacts only after byte-for-byte checking
 # the actual extracted core and physical preparation against the exact ZIP.
 Add-Type -AssemblyName System.IO.Compression.FileSystem
 $zip=[IO.Compression.ZipFile]::OpenRead("$cs\build\ALL\l4-production\baseline-task1-before-production.zip")
 try {
  $entry=$zip.GetEntry('CommunityShaders/src/Features/GPUParticles.cpp')
  if(!$entry){throw 'Exact Task1 baseline missing'}
  $reader=New-Object IO.StreamReader($entry.Open());try{$source=$reader.ReadToEnd()}finally{$reader.Dispose()}
  foreach($item in @(@('particle_frame_under_test.h','void GPUParticles::CreateUpdateShaders()','void GPUParticles::Draw()'),@('inputs_physical_under_test.h','void GPUParticles::BuildEmitterRenderData()','bool GPUParticles::ResolveCameraMatrices('))){
   $a=$source.IndexOf($item[1]);$b=$source.IndexOf($item[2],$a+$item[1].Length)
   if($a -lt 0 -or $b -le $a){throw 'Baseline extraction anchors changed'}
   $actual=[IO.File]::ReadAllText("$redInputs\$($item[0])")
   if(!$actual.Contains($source.Substring($a,$b-$a))){throw "Task1 extracted body mismatch: $($item[0])"}
  }
  foreach($entry in $zip.Entries){if($entry.FullName -like 'CommunityShaders/src/Features/*'){$dest=Join-Path "$build\baseline" $entry.FullName;New-Item -ItemType Directory -Force (Split-Path -Parent $dest)|Out-Null;[IO.Compression.ZipFileExtensions]::ExtractToFile($entry,$dest,$true)}}
 }finally{$zip.Dispose()}
 # No file tool supports recursive fixture copying. Never modify production for RED.
 Copy-Item "$redInputs\*" $build -Recurse -Force
 [IO.File]::WriteAllText("$build\production-red.cpp",@'
#define TRANSMITTANCE_INPUTS_PROBE
#define main old_lifecycle_main
#include "particle_frame_inputs_host.cpp"
#undef main
template<class P>bool Published(P& p){if constexpr(requires{p.QueryTransmittance(globals::state->frameCount);})return bool(p.QueryTransmittance(globals::state->frameCount));else return false;}
int main(){try{Ptr<ID3D11Device> d;Ptr<ID3D11DeviceContext> c;HR(D3D11CreateDevice(nullptr,D3D_DRIVER_TYPE_WARP,nullptr,D3D11_CREATE_DEVICE_DEBUG,nullptr,0,D3D11_SDK_VERSION,&d,nullptr,&c));globals::d3d::device=d.get();globals::d3d::context=c.get();GPUParticles p;Init(p);Next();p.emitters[0].volume=true;p.EarlyPrepass();GPUParticles::PhysicalInputs inputs;Check(Ready(p,true),"Task1 exact Early core succeeds");Check(p.QueryPhysicalInputs(globals::state->frameCount,inputs),"Task1 exact Early physical inputs succeed");std::cout<<"BASELINE_CORE_AND_PHYSICAL=PASS\n";Check(Published(p),"Early must publish real layered transmittance field when requested");return 0;}catch(const std::exception& e){std::cout<<"FAIL: "<<e.what()<<'\n';return 1;}}
'@,$encoding)
 $vs='C:\Program Files\Microsoft Visual Studio\18\Community'
 Import-Module "$vs\Common7\Tools\Microsoft.VisualStudio.DevShell.dll"
 Enter-VsDevShell -VsInstallPath $vs -SkipAutomaticLocation -DevCmdArguments '-arch=x64 -host_arch=x64'|Out-Null
 Push-Location $build
 try{
  & cl.exe /nologo /EHsc /std:c++20 /W4 /WX /I "$build" /I "$build\baseline\CommunityShaders\src\Features" /I "$cs\src\Features" production-red.cpp /Fe:production-red.exe /link d3d11.lib d3dcompiler.lib
  if($LASTEXITCODE -ne 0){throw 'Behavioral RED must compile'}
  $output=& .\production-red.exe;$exit=$LASTEXITCODE;$output|Write-Output
  if($exit -eq 0 -or ($output -join "`n") -notmatch 'FAIL: Early must publish real layered transmittance field when requested'){throw 'Wrong behavioral RED'}
  Write-Output 'TRANSMITTANCE_PRODUCTION_BASELINE_RED=PASS (exact Task1 extracted Early succeeds; no field publication)'
 }finally{Pop-Location}
 exit 0
}
# Generate the same actual Task1 host without executing its independent test suite.
$setup=[IO.File]::ReadAllText("$dir\run_transmittance_inputs_probe.ps1")
$setup=$setup.Substring($setup.IndexOf('# Reuse the existing production lifecycle'))
$setup=$setup.Substring(0,$setup.IndexOf('$negative=@'))
$setup=$setup.Replace('l4-input-tests','l4-production-tests')
. ([scriptblock]::Create($setup))
# The L4 panel reads this type, but the Volume-only host never owns native sun depth.
$sunRuntime=[IO.File]::ReadAllText("$cs\src\Features\GPUParticlesSunShadowRuntime.h")
$sunReceipt=SliceText $sunRuntime 'struct Receipt' 'struct Rasterizer'
[IO.File]::WriteAllText("$build\mesh_sun_receipt.h",$sunReceipt,$encoding)
$members=[IO.File]::ReadAllText("$build\inputs_members.h")
# Exact public API section, excluding the following emitter-reload documentation.
$a=$header.IndexOf('void RequestTransmittance(');$b=$header.IndexOf('transmittanceConfiguration;',$a)+'transmittanceConfiguration;'.Length
$b=$header.IndexOf('static_assert(GPUParticlesTransmittance::MaximumSlots == kMaxParticleCapacity);',$a)+'static_assert(GPUParticlesTransmittance::MaximumSlots == kMaxParticleCapacity);'.Length
$members=[IO.File]::ReadAllText("$build\inputs_members.h")+"`n static constexpr uint32_t kMaxParticleCapacity=4194304;`n"+$header.Substring($a,$b-$a)+@'
 void ClearShaderCache();void ApplyShaderCacheClear();bool shaderCompilationAttempted=false;
 struct {} screenSpaceBounce; // No late screen-space bounce owner in this fixture.
 FlagShader renderVSCulled,renderVSSorted,renderPSProbe,anchorProbeVS,anchorProbePS;
 FlagShader cullCS,sortBuildCS,sortHistogramCS,sortScanCS,sortScatterCS;
 struct {bool compilationAttempted=false;FlagShader shader;}pointLighting;
'@
[IO.File]::WriteAllText("$build\inputs_members.h",$members,$encoding)
$hostText=[IO.File]::ReadAllText("$build\particle_frame_inputs_host.cpp")
$a=$hostText.IndexOf('namespace Util {inline bool failCompute=');$b=$hostText.IndexOf(' #include', $a)
# Replace only the one-line existing compiler adapter. It still compiles actual core shaders.
$lineEnd=$hostText.IndexOf("`n",$a)
# Extract actual shared compiler stage admission AND device-child creation.
# A hand-written GS dispatcher would hide unsupported real production entrypoints.
$utility=[IO.File]::ReadAllText("$cs\src\Utils\D3D.cpp").Replace("`r`n","`n")
$profile=SliceText $utility 'if (!_stricmp(ProgramType, "ps_5_0"))' '// Add null terminating entry'
$creation=SliceText $utility 'if (!_stricmp(ProgramType, "ps_5_0")) {' "`n`t}`n`n`t// RAII wrapper for D3D mapped resources"
$creation=$creation.Replace('DX::ThrowIfFailed','HR') # fixture HRESULT exception adapter only
[IO.File]::WriteAllText("$build\actual_shader_compiler_dispatch.h",$profile+"`n"+$creation,$encoding)
$identity=SliceText $utility 'if (bytecode) {' 'if (shaderErrors)'
$compiler=@'
namespace Util {inline bool failCompute=false,failTransmittance=false,failDiagnostic=false;inline unsigned compileCalls=0,l4CompileCalls=0;
ID3D11DeviceChild* CompileShader(const wchar_t* path,const std::vector<std::pair<const char*,const char*>>& defines,const char* stage,const char* program="main",uint64_t* bytecodeIdentity=nullptr,std::vector<uint8_t>* bytecode=nullptr){
 if(bytecodeIdentity)*bytecodeIdentity=0;if(bytecode)bytecode->clear();
 ++compileCalls;bool l4=std::wcsstr(path,L"Transmittance")!=nullptr;if(l4)++l4CompileCalls;
 if((std::wcsstr(path,L"Diagnostic")&&failDiagnostic)||(l4&&failTransmittance)||(!l4&&failCompute))return nullptr;
 const char* ProgramType=stage;auto* device=globals::d3d::device;std::vector<D3D_SHADER_MACRO> macros;
 for(const auto& define:defines)macros.push_back({define.first,define.second});
 __PROFILE__
 macros.push_back({"WINPC",""});macros.push_back({"DX11",""});macros.push_back({nullptr,nullptr});
 std::wstring file=(l4||std::wcsstr(path,L"VolumeVS"))?std::wstring(L"GPUParticles/")+std::wstring(path).substr(std::wstring(path).find_last_of(L'\\')+1):(std::wcsstr(path,L"Simulate")?L"SimulateCS.hlsl":L"EmitCS.hlsl");
 Ptr<ID3DBlob> blob,errors;auto hr=D3DCompileFromFile(file.c_str(),macros.data(),D3D_COMPILE_STANDARD_FILE_INCLUDE,program,stage,D3DCOMPILE_ENABLE_STRICTNESS|D3DCOMPILE_OPTIMIZATION_LEVEL3,0,&blob,&errors);if(errors)std::cout<<(const char*)errors->GetBufferPointer();HR(hr);
 ID3DBlob* shaderBlob=blob.get();
 __IDENTITY__
 __CREATE__
}}
'@
$compiler=$compiler.Replace('__PROFILE__',$profile).Replace('__IDENTITY__',$identity).Replace('__CREATE__',$creation)
if($a -lt 0 -or $lineEnd -le $a){throw 'Core compiler adapter anchor missing'}
$hostText=$hostText.Remove($a,$lineEnd-$a).Insert($a,$compiler)
$hostText=$hostText.Replace('bool renderVS=true,renderPS=true,additiveBlendState=true,linearClampSampler=true;','FlagShader renderVS{true},renderPS{true};bool additiveBlendState=true,linearClampSampler=true;')
$hostText=$hostText.Replace('inline void TextWrapped(const char*){}',@'
inline void TextWrapped(const char*){}
inline int requestedMode=-1,requestedCascade=-1,requestedLayer=-1;inline float requestedDepth=-1;inline std::vector<std::string> facts;
inline bool TreeNode(const char*){return true;}inline void TreePop(){}
inline bool Button(const char*){return false;}inline void SameLine(){}
inline void SetClipboardText(const char*){throw std::runtime_error("Unrequested clipboard operation outside L4 fixture scope");}
inline bool Combo(const char*,int* value,const char* const*,int){if(requestedMode<0)return false;*value=requestedMode;requestedMode=-1;return true;}
inline bool SliderInt(const char* label,int* value,int,int){int& request=std::strstr(label,"cascade")?requestedCascade:requestedLayer;if(request<0)return false;*value=request;request=-1;return true;}
inline bool SliderFloat(const char*,float* value,float,float){if(requestedDepth<0)return false;*value=requestedDepth;requestedDepth=-1;return true;}
'@)
$hostText=$hostText.Replace('last=text;','last=text;facts.push_back(text);')
# Move capture storage before the actual templated Text helper uses it.
$hostText=$hostText.Replace('inline std::string last;','inline std::vector<std::string> facts;inline std::string last;').Replace('inline float requestedDepth=-1;inline std::vector<std::string> facts;','inline float requestedDepth=-1;')
$start=$hostText.IndexOf('struct Renderer{');$end=$hostText.IndexOf('rendererStorage;', $start)+'rendererStorage;'.Length
$hostText=$hostText.Remove($start,$end-$start).Insert($start,@'
struct Renderer{bool main=true;Ptr<ID3D11Texture2D> texture;Ptr<ID3D11RenderTargetView> target;
struct Target{ID3D11RenderTargetView* RTV=nullptr;ID3D11Texture2D* texture=nullptr;};struct Runtime{Target renderTargets[1];}runtime;
Runtime& GetRuntimeData(){if(!texture&&globals::d3d::device){D3D11_TEXTURE2D_DESC d{};d.Width=d.Height=1024;d.MipLevels=d.ArraySize=d.SampleDesc.Count=1;d.Format=DXGI_FORMAT_R32G32B32A32_FLOAT;d.BindFlags=D3D11_BIND_RENDER_TARGET|D3D11_BIND_SHADER_RESOURCE;HR(globals::d3d::device->CreateTexture2D(&d,nullptr,&texture));HR(globals::d3d::device->CreateRenderTargetView(texture.get(),nullptr,&target));}runtime.renderTargets[0]={main?target.get():nullptr,main?texture.get():nullptr};return runtime;}}rendererStorage;
'@)
$stateHeader=[IO.File]::ReadAllText("$cs\src\State.h")
$a=$stateHeader.IndexOf('bool IsFullScreenMenuOpen() const');$b=$stateHeader.IndexOf('}', $a)
$hostText=$hostText.Replace('bool menu=false;', 'bool menu=false,isMapMenuOpen=false,isStatsMenuOpen=false;'+$stateHeader.Substring($a,$b+1-$a))
$hostText=$hostText.Replace('inline void TextWrapped(const char*){}','inline void TextWrapped(const char*){} inline bool Checkbox(const char*,bool*){return false;}')
$hostText="#define TRANSMITTANCE_PRODUCTION_PROBE`n#define TracyD3D11Zone(...)`n"+$hostText
[IO.File]::WriteAllText("$build\particle_frame_inputs_host.cpp",$hostText,$encoding)
$support=[IO.File]::ReadAllText("$build\inputs_support.h")
$support=$support.Replace('struct ShadowNode {',@'
namespace RE {struct NiDirectionalLight {NiPoint3 travel{0,0,1};const NiPoint3& GetWorldDirection()const{return travel;}};}
template<class T>T skyrim_cast(RE::NiDirectionalLight* p){return static_cast<T>(p);}
struct SunObject {struct {RE::NiDirectionalLight* value=nullptr;auto* get()const{return value;}}light;};
struct ShadowNode {
'@)
$support=$support.Replace('Sun* sunShadowDirLight=nullptr;','Sun* sunShadowDirLight=nullptr;SunObject* sunLight=nullptr;')
$support=$support.Replace('class Deferred {public:','class Deferred {public: inline static Deferred* active=nullptr;static Deferred* GetSingleton(){return active;}')
$support+=@'
struct FlagShader {bool value=false;FlagShader()=default;FlagShader(bool v):value(v){};FlagShader& operator=(std::nullptr_t){value=false;return *this;}FlagShader& operator=(bool v){value=v;return *this;}explicit operator bool()const{return value;}};
#include "GPUParticlesTransmittance.h"
#include "GPUParticlesTransmittanceDiagnostic.h"
#include "GPUParticlesTransmittanceConsumer.h"
namespace RE {struct Sky {enum class Flags {kHideSky};struct {bool hidden=false;bool any(Flags)const{return hidden;}}flags;};}
namespace globals::game {inline RE::Sky fixtureSky;inline RE::Sky* sky=&fixtureSky;}
namespace globals {struct ShaderCacheFixture {bool enabled=true;bool IsEnabled()const{return enabled;}};inline ShaderCacheFixture cacheStorage;inline ShaderCacheFixture* shaderCache=&cacheStorage;}
'@
[IO.File]::WriteAllText("$build\inputs_support.h",$support,$encoding)
$physical=[IO.File]::ReadAllText("$build\inputs_physical_under_test.h")
# The old hosts have no surface emitters. Only the shape-specific resource
# collector is substituted; Early, root admission and the Producer stay real.
$rootEnd=if($text.Contains('void GPUParticles::Prepass()')){'void GPUParticles::Prepass()'}else{'void GPUParticles::EarlyPrepass()'}
$root=SliceText $text 'void GPUParticles::InvalidateTransmittance()' $rootEnd
$collector=SliceText $root 'void GPUParticles::BuildTransmittanceSurfaceDraws(' 'GPUParticlesTransmittance::Field GPUParticles::QueryTransmittance('
$emptySurfaceCollector=@'
void GPUParticles::BuildTransmittanceSurfaceDraws(GPUParticlesTransmittance::Input& input) {
    if (!input.surfaces.empty() || std::any_of(emitters.begin(), emitters.end(), [](const auto& e){return e.castShadows && !e.volume;}))
        throw std::runtime_error("Surface caster outside legacy L4 Volume fixture scope");
}
'@
$physical+=$root.Replace($collector,$emptySurfaceCollector+"`n")
$physical+=SliceText $text 'void GPUParticles::ClearShaderCache()' 'void GPUParticles::DataLoaded()'
[IO.File]::WriteAllText("$build\inputs_physical_under_test.h",$physical,$encoding)
$runner=$runner.Replace('"$dir\transmittance_inputs_probe.cpp"','"$dir\transmittance_production_probe.cpp"')
$runner=$runner.Replace('"$dir\particle_frame_lifecycle_probe.cpp"','"$dir\transmittance_production_probe.cpp"')
# The production input adapter is declared in the same class; real function bodies
# are appended by the original extraction runner before compilation.
[IO.File]::WriteAllText("$build\run-production-extracted.ps1",$runner,$encoding)
New-Item -ItemType Directory -Force "$build\GPUParticles","$build\Common" | Out-Null
foreach($file in @('VolumeVS.hlsl','TransmittanceDiagnosticPS.hlsl','TransmittanceCommon.hlsli','TransmittanceDeltaVS.hlsl','TransmittanceDeltaGS.hlsl','TransmittanceDeltaPS.hlsl','TransmittancePrefixCS.hlsl','VolumeDensity.hlsli','VolumeCommon.hlsli','VolumeIntegration.hlsli','MaterialInputs.hlsli')){Copy-Item "$cs\features\GPUParticles\Shaders\GPUParticles\$file" "$build\GPUParticles\$file" -Force}
New-Item -ItemType Directory -Force "$build\Common" | Out-Null
Copy-Item "$cs\package\Shaders\Common\GPUParticlesTransmittanceQuery.hlsli" "$build\Common\GPUParticlesTransmittanceQuery.hlsli" -Force
# The admission macro must come from the real compiler, not fixture defines.
[IO.File]::WriteAllText("$build\GPUParticles\TransmittanceCompilerGS.hlsl","#ifndef GEOMETRYSHADER`n#error Missing actual shared geometry admission macro`n#endif`n"+[IO.File]::ReadAllText("$cs\features\GPUParticles\Shaders\GPUParticles\TransmittanceDeltaGS.hlsl"),$encoding)
# Test-only access to the real producer's private resource members enables an
# actual D3D Map failure on batch two; no method body or scheduler is replaced.
foreach($file in @('GPUParticlesTransmittanceConsumer.h','GPUParticlesTransmittanceDiagnostic.h','GPUParticlesTransmittanceData.h','GPUParticlesTransmittanceBindings.h','GPUParticlesTransmittance.h','GPUParticlesTransmittanceCapture.h','GPUParticlesTransmittanceCaptureProbes.h','GPUParticlesTransmittanceCaptureReplay.h','GPUParticlesTransmittanceCaptureStages.h')){
 $value=[IO.File]::ReadAllText("$cs\src\Features\$file")
 if($file -eq 'GPUParticlesTransmittance.h'){$value=$value.Replace('class Producer','struct Producer')}
 if($file -eq 'GPUParticlesTransmittanceDiagnostic.h'){$value=$value.Replace('class Diagnostic','struct Diagnostic')}
 [IO.File]::WriteAllText("$build\$file",$value,$encoding)
}
& powershell.exe -NoProfile -ExecutionPolicy Bypass -File "$build\run-production-extracted.ps1"
if($LASTEXITCODE -ne 0){throw 'Production executable failed'}
Write-Output 'TRANSMITTANCE_PRODUCTION_GREEN=PASS'
if(!$SkipNegative -and !$env:L4_ONLY){
 $producerPath="$build\GPUParticlesTransmittance.h"
 $gsPath="$build\GPUParticles\TransmittanceDeltaGS.hlsl"
 $prefixPath="$build\GPUParticles\TransmittancePrefixCS.hlsl"
 $commonPath="$build\Common\GPUParticlesTransmittanceQuery.hlsli"
 $producer=[IO.File]::ReadAllText($producerPath);$gs=[IO.File]::ReadAllText($gsPath);$prefixShader=[IO.File]::ReadAllText($prefixPath);$common=[IO.File]::ReadAllText($commonPath)
 Copy-Item "$build\particle-frame.exe" "$build\production-positive.exe" -Force
 try{
  foreach($mode in @('scratch','global','batch','prefix','uv','depth','stale','failed','gs-admission','gs-factory')){
   $p=$producer;$g=$gs;$s=$prefixShader;$h=$common;$mutatedHost=$hostText
   switch($mode){
    'scratch' {
     # Mutate the original Volume batch clear, not the new, separate surface pass.
     $p=[regex]::Replace($p,'context->ClearRenderTargetView\(scratchTarget\.Get\(\), zero\);(?=\s+auto\* rt = scratchTarget\.Get\(\);)','/* omitted Volume scratch clear */')
     $expected='global field cleared between frames'
    }
    'global' {$p=$p.Replace('context->ClearUnorderedAccessViewFloat(prefixOutput.Get(), zero);','/* omitted global clear */');$expected='global field cleared between frames'}
    'batch' {$p=$p.Replace('start += BatchSlots','start += BatchSlots * 2');$expected='batch boundaries and both cascades agree with double oracle'}
    'prefix' {$s=$s.Replace('globalPrefix[coord]=globalPrefix[coord]+batchPrefix;','globalPrefix[coord]=globalPrefix[coord];');$expected='real Delta VS/GS/PS plus Prefix matches uniform double optical-depth oracle'}
    'uv' {$g=$g.Replace('uv.x*2-1','uv.x');$expected='real field query T1 and partial .5/full ln2 reference'}
    'depth' {$h=$h.Replace('sourceDepth[cascade] == 0 ? uvDepth.z : 1 - uvDepth.z','sourceDepth[cascade] == 0 ? 1 - uvDepth.z : uvDepth.z');$expected='real field query T1 and partial .5/full ln2 reference'}
    'stale' {$p=$p.Replace('!(current == publishedIdentity)','((void)current, false)');$expected='changed material generation cannot accept stale field'}
    'failed' {$p=[regex]::Replace($p,'published = false;\s+publishedIdentity = \{\};\s+publishedLight = \{\};','/* retained failed publication */');$expected='second batch identity failure is fail-closed without core revocation or resimulation'}
    'gs-admission' {$mutatedHost=[regex]::Replace($mutatedHost,'else if \(!_stricmp\(ProgramType, "gs_5_0"\)\)\s+macros.push_back\(\{ "GEOMETRYSHADER", "" \}\);','');$expected='actual shared compiler GS admission and factory create a real geometry shader'}
    'gs-factory' {$mutatedHost=[regex]::Replace($mutatedHost,'\} else if \(!_stricmp\(ProgramType, "gs_5_0"\)\) \{\s+ID3D11GeometryShader\* regShader;\s+HR\(device->CreateGeometryShader\(shaderBlob->GetBufferPointer\(\), shaderBlob->GetBufferSize\(\), nullptr, &regShader\)\);\s+return regShader;','');$expected='actual shared compiler GS admission and factory create a real geometry shader'}
   }
   if($p -eq $producer -and $g -eq $gs -and $s -eq $prefixShader -and $h -eq $common -and $mutatedHost -eq $hostText){throw "Missing negative anchor $mode"}
   $mutant="$build\mutants\$mode";New-Item -ItemType Directory -Force $mutant|Out-Null
   foreach($entry in @(@($producerPath,$p),@($gsPath,$g),@($prefixPath,$s),@($commonPath,$h),@("$build\particle_frame_inputs_host.cpp",$mutatedHost))){[IO.File]::WriteAllText($entry[0],$entry[1],$encoding);Copy-Item $entry[0] "$mutant\$(Split-Path $entry[0] -Leaf)" -Force}
   $log="$legacyLogRoot\task-3-negative-$mode.log"
   $process=Start-Process powershell.exe -ArgumentList "-NoProfile -ExecutionPolicy Bypass -File `"$build\run-production-extracted.ps1`"" -NoNewWindow -Wait -PassThru -RedirectStandardOutput $log -RedirectStandardError "$legacyLogRoot\task-3-negative-$mode-stderr.log"
   $status=$process.ExitCode;$output=[IO.File]::ReadAllText($log)
   if($status -eq 0 -or $output -notmatch [regex]::Escape("FAIL: $expected") -or $output -match 'error C[0-9]+'){throw "Negative $mode did not compile and fail the designated executable assertion; see task-3-negative-$mode.log"}
   Copy-Item "$build\particle-frame.exe" "$mutant\production-negative.exe" -Force
   Write-Output "PRODUCTION_NEGATIVE_${mode}=PASS (compiled; expected executable assertion rejected)"
  }
 }finally{
  [IO.File]::WriteAllText($producerPath,$producer,$encoding);[IO.File]::WriteAllText($gsPath,$gs,$encoding);[IO.File]::WriteAllText($prefixPath,$prefixShader,$encoding);[IO.File]::WriteAllText($commonPath,$common,$encoding)
  [IO.File]::WriteAllText("$build\particle_frame_inputs_host.cpp",$hostText,$encoding)
  Copy-Item "$build\production-positive.exe" "$build\particle-frame.exe" -Force
 }
 Write-Output 'PRODUCTION_FIXTURES_RESTORED=PASS (normal headers/shaders/positive executable)'
}
if(!$SkipNegative -and !$env:L4_ONLY){
 $physicalPath="$build\inputs_physical_under_test.h";$bindingsPath="$build\GPUParticlesTransmittanceBindings.h";$dataPath="$build\GPUParticlesTransmittanceData.h"
 $physical=[IO.File]::ReadAllText($physicalPath);$bindings=[IO.File]::ReadAllText($bindingsPath);$data=[IO.File]::ReadAllText($dataPath)
 $extracted=[IO.File]::ReadAllText("$build\particle_frame_under_test.h")
 $diagnosticShaderPath="$build\GPUParticles\TransmittanceDiagnosticPS.hlsl";$diagnosticShader=[IO.File]::ReadAllText($diagnosticShaderPath)
 $savedOnly=$env:L4_DIAGNOSTIC_ONLY;$env:L4_DIAGNOSTIC_ONLY='1'
 try{
  foreach($mode in @('diagnostic-strict','diagnostic-dedupe','diagnostic-b4','diagnostic-travel','affine-inverse')){
   $ph=$physical;$bi=$bindings;$da=$data;$ds=$diagnosticShader;$source=$text;$negativeRunner=$runner
   switch($mode){
    'diagnostic-strict' {$ph=$ph.Replace('const auto field = QueryTransmittance(globals::state->frameCount);','const auto field = transmittance.Query(transmittance.publishedIdentity, transmittance.publishedLight);');$expected='diagnostic consumes strict root current identity only'}
    'diagnostic-dedupe' {$a=$source.IndexOf('if (decision == GPUParticlesUtil::PostProcessDrawGate::Decision::AlreadyDrawn)');$b=$source.IndexOf('return;',$a);if($b -lt $a){throw 'Missing actual outer dedupe anchor'};$source=$source.Insert($b,'DrawTransmittanceDiagnostic(main.RTV);');$expected='repeated real outer hooks deduplicate diagnostic and simulation'}
    'diagnostic-b4' {$bi=$bi.Replace('context->PSSetConstantBuffers(4, 1, &cb);','/* omitted diagnostic b4 restoration */');$expected='diagnostic PS b4 restored'}
    'diagnostic-travel' {$ds=$ds.Replace('transmittanceSourceDepth[cascade] == 0 ? travel : 1 - travel','travel');$expected='reversed diagnostic travel front quarter back preserve physical meaning'}
    'affine-inverse' {$da=$da.Replace('std::abs(m._44 - 1.f) <= 4 * std::numeric_limits<float>::epsilon()','m._44 == 1');$expected='real nonbinary affine inverse rounding is accepted without normalization'}
   }
   if($ph -eq $physical -and $bi -eq $bindings -and $da -eq $data -and $ds -eq $diagnosticShader -and $source -eq $text){throw "Missing diagnostic negative anchor $mode"}
   $mutant="$build\mutants\$mode";New-Item -ItemType Directory -Force $mutant|Out-Null
   foreach($entry in @(@($physicalPath,$ph),@($bindingsPath,$bi),@($dataPath,$da),@($diagnosticShaderPath,$ds))){[IO.File]::WriteAllText($entry[0],$entry[1],$encoding);Copy-Item $entry[0] "$mutant\$(Split-Path $entry[0] -Leaf)" -Force}
   if($source -ne $text){$sourcePath="$mutant\GPUParticles.cpp";[IO.File]::WriteAllText($sourcePath,$source,$encoding);$negativeRunner=$negativeRunner.Replace('[IO.File]::ReadAllText("$cs\src\Features\GPUParticles.cpp")',"[IO.File]::ReadAllText('$sourcePath')")}
   [IO.File]::WriteAllText("$mutant\run-negative.ps1",$negativeRunner,$encoding)
   $log="$legacyLogRoot\task-3-negative-$mode.log"
   $process=Start-Process powershell.exe -ArgumentList "-NoProfile -ExecutionPolicy Bypass -File `"$mutant\run-negative.ps1`"" -NoNewWindow -Wait -PassThru -RedirectStandardOutput $log -RedirectStandardError "$legacyLogRoot\task-3-negative-$mode-stderr.log"
   $output=[IO.File]::ReadAllText($log)
   if($process.ExitCode -eq 0 -or $output -notmatch [regex]::Escape("FAIL: $expected") -or $output -match 'error C[0-9]+'){throw "Diagnostic negative $mode did not compile then fail designated assertion"}
   Copy-Item "$build\particle-frame.exe" "$mutant\diagnostic-negative.exe" -Force
   Write-Output "DIAGNOSTIC_NEGATIVE_${mode}=PASS (compiled; designated executable assertion rejected)"
  }
 }finally{
  [IO.File]::WriteAllText($physicalPath,$physical,$encoding);[IO.File]::WriteAllText($bindingsPath,$bindings,$encoding);[IO.File]::WriteAllText($dataPath,$data,$encoding)
  [IO.File]::WriteAllText("$build\run-production-extracted.ps1",$runner,$encoding)
  [IO.File]::WriteAllText("$build\particle_frame_under_test.h",$extracted,$encoding)
  [IO.File]::WriteAllText($diagnosticShaderPath,$diagnosticShader,$encoding)
  $env:L4_DIAGNOSTIC_ONLY=$savedOnly
  Copy-Item "$build\production-positive.exe" "$build\particle-frame.exe" -Force
 }
 Write-Output 'DIAGNOSTIC_FIXTURES_RESTORED=PASS'
}


