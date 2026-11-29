$ErrorActionPreference = 'Stop'
$dir = Split-Path -Parent $MyInvocation.MyCommand.Path
$root = (Resolve-Path (Join-Path $dir '..\..')).Path
$cs = Join-Path $root 'CommunityShaders'
. "$dir\legacy_regression_paths.ps1"
$build = Resolve-LegacyRegressionBuildDirectory (Join-Path $cs 'build\ALL\l3b-regression')
New-Item -ItemType Directory -Path $build -Force | Out-Null
$encoding = New-Object Text.UTF8Encoding($false)
$runtime = [IO.File]::ReadAllText((Join-Path $cs 'src\Features\ParticleShadowRuntimeImplementation.h'))
$start = $runtime.IndexOf('namespace ParticleShadowRuntime', [StringComparison]::Ordinal)
[IO.File]::WriteAllText((Join-Path $build 'l3b_runtime_under_test.h'), $runtime.Substring($start), $encoding)
$helpers = [IO.File]::ReadAllText((Join-Path $cs 'src\Features\LightLimitFixParticleLighting.h'))
$start = $helpers.IndexOf('namespace ParticleLightDetail', [StringComparison]::Ordinal)
$end = $helpers.IndexOf('void LightLimitFix::CaptureParticleShadow(', [StringComparison]::Ordinal)
[IO.File]::WriteAllText((Join-Path $build 'l3b_frozen_helpers_under_test.h'), $helpers.Substring($start, $end-$start), $encoding)
$fixture = [IO.File]::ReadAllText((Join-Path $dir 'l3b_frozen_consumer_probe.cpp'))
$end = $fixture.IndexOf('namespace ParticleShadowRuntime {', [StringComparison]::Ordinal)
$fixture = $fixture.Substring(0,$end).Replace('T* get() const', 'void copy_from(T* p) { value=p; } void operator=(std::nullptr_t) { value.Reset(); } T* get() const')
$fixture = $fixture.Replace('struct BSShadowLight : BSLight {', 'template<class T> struct NiPointer : std::shared_ptr<T> { void reset(T* p) { std::shared_ptr<T>::operator=(std::shared_ptr<T>(p,[](T*){})); } }; struct BSShadowLight : BSLight {')
$fixture = $fixture.Replace('struct BSShadowLight : BSLight {', 'class BSShadowLight : public BSLight { public:')
$fixture = $fixture.Replace('NiLight storage;', 'Runtime& GetRuntimeData() { return runtime; } Runtime& GetVRRuntimeData() { return runtime; } NiLight storage;')
[IO.File]::WriteAllText((Join-Path $build 'l3b_runtime_fixture.h'), $fixture, $encoding)
$vs = 'C:\Program Files\Microsoft Visual Studio\18\Community'
Import-Module (Join-Path $vs 'Common7\Tools\Microsoft.VisualStudio.DevShell.dll')
Enter-VsDevShell -VsInstallPath $vs -SkipAutomaticLocation -DevCmdArguments '-arch=x64 -host_arch=x64' | Out-Null
Push-Location $build
try {
 & cl.exe /nologo /EHsc /std:c++latest /W4 /WX /O2 /I "$build" /I "$cs\src\Features" "$dir\l3b_runtime_diagnostics_probe.cpp" /Fe:"$build\l3b_runtime_diagnostics.exe" /link d3d11.lib dxguid.lib
 if ($LASTEXITCODE -ne 0) { throw 'runtime diagnostics cl failed' }
 & "$build\l3b_runtime_diagnostics.exe"
 if ($LASTEXITCODE -ne 0) { throw 'runtime diagnostics behavior failed' }
} finally { Pop-Location }
