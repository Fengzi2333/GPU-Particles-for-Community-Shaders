param([ValidatePattern('\A[A-Za-z0-9][A-Za-z0-9_-]{0,63}\z')][string]$Label = ('budget-' + [DateTime]::UtcNow.ToString('yyyyMMdd-HHmmss-fff')), [switch]$NegativeControl, [switch]$SkipProductionSyntax)
$ErrorActionPreference = 'Stop'
$root = (Resolve-Path (Join-Path $PSScriptRoot '..\..')).Path
$parent = Join-Path $root 'CommunityShaders\build\ALL\mesh-20261114\shadow-budget01'
$build = Join-Path $parent $Label
if (Test-Path -LiteralPath $build) { throw "Refusing existing run: $build" }
for ($ancestor = Get-Item (Join-Path $root 'CommunityShaders\build\ALL'); $ancestor; $ancestor = $ancestor.Parent) { if ($ancestor.Attributes -band [IO.FileAttributes]::ReparsePoint) { throw 'Reparse evidence ancestor' } }
if ((Test-Path $parent) -and ((Get-Item $parent).Attributes -band [IO.FileAttributes]::ReparsePoint)) { throw 'Reparse evidence parent' }
New-Item -ItemType Directory -Path $build | Out-Null
$utf8 = New-Object Text.UTF8Encoding($false)
$feature = Join-Path $root 'CommunityShaders\src\Features'
$paths = @('GPUParticles.cpp','GPUParticles.h','LightLimitFix.cpp','ParticleLightingResources.h','ParticleShadowAtlasSnapshot.h','ParticleShadowRuntime.h','ParticleShadowRuntimeImplementation.h') | ForEach-Object { Join-Path $feature $_ }
$paths += @(Get-ChildItem $feature -Filter 'GPUParticlesMesh*.h' -File | ForEach-Object { $_.FullName })
$paths += @("$PSScriptRoot\mesh_shadow_budget_probe.cpp","$PSScriptRoot\mesh_render_probe.cpp",$PSCommandPath)
function Snapshot([string]$name) { $text=(($paths | Sort-Object -Unique | ForEach-Object { "$((Get-FileHash -Algorithm SHA256 -LiteralPath $_).Hash)  $_" }) -join "`n")+"`n";[IO.File]::WriteAllText("$build\$name.sha256.txt",$text,$utf8);return $text }
$before=Snapshot 'sources-before'
function Native([string]$exe,[string[]]$arguments,[string]$stage,[int]$expected=0) {
 $quoted=($arguments | ForEach-Object { '"'+[regex]::Replace([regex]::Replace($_,'(\\*)"','$1$1\"'),'(\\+)$','$1$1')+'"' }) -join ' '
 [IO.File]::WriteAllText("$build\$stage.command.txt",$exe+"`n"+($arguments -join "`n"),$utf8)
 $start=@{FilePath=$exe;WorkingDirectory=$build;NoNewWindow=$true;PassThru=$true;RedirectStandardOutput="$build\$stage.stdout.log";RedirectStandardError="$build\$stage.stderr.log"}
 if($quoted){$start.ArgumentList=$quoted}
 # Wait for the actual tool, not its long-lived MSVC telemetry descendants.
 $p=Start-Process @start
 $null=$p.Handle # Cache the handle so PowerShell 5.1 retains the real ExitCode.
 $p.WaitForExit()
 [IO.File]::AppendAllText("$build\native-exits.log","$stage=$($p.ExitCode)`n",$utf8);Write-Output "$stage=$($p.ExitCode)"
 if($p.ExitCode -ne $expected){throw "$stage expected $expected; see $build"}
}
function Extract([string]$text,[string]$signature) {
 $start=$text.IndexOf($signature,[StringComparison]::Ordinal);if($start -lt 0){throw "Missing $signature"}
 $open=$text.IndexOf('{',$start);$depth=1;$end=$open+1
 while($depth -gt 0 -and $end -lt $text.Length){if($text[$end] -eq '{'){$depth++};if($text[$end] -eq '}'){$depth--};$end++}
 if($depth){throw "Unbalanced $signature"};return $text.Substring($start,$end-$start)+"`n"
}
try {
 $vs='C:\Program Files\Microsoft Visual Studio\18\Community'
 Import-Module (Join-Path $vs 'Common7\Tools\Microsoft.VisualStudio.DevShell.dll')
 Enter-VsDevShell -VsInstallPath $vs -SkipAutomaticLocation -DevCmdArguments '-arch=x64 -host_arch=x64' | Out-Null
 $cl=(Get-Command cl.exe).Source
 if(!$SkipProductionSyntax){
  [xml]$project=[IO.File]::ReadAllText((Join-Path $root 'CommunityShaders\build\ALL\CommunityShaders.vcxproj'))
  $group=@($project.Project.ItemDefinitionGroup)|Where-Object{$_.Condition -like '*Release|x64*'}|Select-Object -First 1
  $args=@('/nologo','/EHsc','/std:c++latest','/Zs','/W3','/DNOMINMAX','/external:W0','/Zc:__cplusplus','/Zc:preprocessor','/utf-8')
  $args+=@($group.ClCompile.AdditionalIncludeDirectories -split ';'|Where-Object{$_ -and $_ -notlike '%(*'}|ForEach-Object{'/I'+$_})
  $args+=@([regex]::Matches($group.ClCompile.AdditionalOptions,'/external:I "([^"]+)"')|ForEach-Object{'/external:I'+$_.Groups[1].Value})
  $args+=@($group.ClCompile.PreprocessorDefinitions -split ';'|Where-Object{$_ -and $_ -notlike '%(*' -and $_ -notlike '*CMAKE_INTDIR*'}|ForEach-Object{'/D'+$_})
  $args+=@($group.ClCompile.DisableSpecificWarnings -split ';'|Where-Object{$_ -match '^\d+$'}|ForEach-Object{'/wd'+$_})
  $args+='/FI'+(Join-Path $root 'CommunityShaders\include\PCH.h')
  Native $cl ($args+"$feature\GPUParticles.cpp") 'production-gp-syntax'
  Native $cl ($args+"$feature\LightLimitFix.cpp") 'production-shadow-syntax'
 }
 $integration=[IO.File]::ReadAllText("$feature\GPUParticlesMeshIntegration.h")
 $gp=[IO.File]::ReadAllText("$feature\GPUParticles.cpp")
 $methods=Extract $gp 'bool GPUParticles::NeedsPointShadows() const'
 foreach($signature in @('bool GPUParticles::NeedsLegacyPointShadows() const','bool GPUParticles::NeedsMeshPointShadows() const','bool GPUParticles::AdmitMeshPointShadowSnapshot(','void GPUParticles::InvalidateMeshPointShadowPublication(','bool GPUParticles::LegacyWantsPointLighting() const','bool GPUParticles::MeshWantsPointLighting() const','void GPUParticles::PublishMeshPointInputs(')){$methods+=Extract $integration $signature}
 [IO.File]::WriteAllText("$build\extracted-gp-shadow.h",$methods,$utf8)
 $runtime=[IO.File]::ReadAllText("$feature\ParticleShadowRuntimeImplementation.h")
 $methods=''
 foreach($signature in @('void PublishSnapshotBudget() noexcept','uint64_t MeshSnapshotBytes() noexcept','uint64_t SnapshotResidentBytes() noexcept','void PollSnapshotRetirement() noexcept')){$methods+=Extract $runtime $signature}
 [IO.File]::WriteAllText("$build\extracted-shadow-counters.h",$methods,$utf8)
 $snapshot=[IO.File]::ReadAllText("$feature\ParticleShadowAtlasSnapshot.h")
 if($NegativeControl){$old='if (budget.meshOnly && (!budget.authorize || !budget.authorize(budget.owner, MeshBytes(), candidateCharge)))';if(!$snapshot.Contains($old)){throw 'Negative patch mismatch'};$snapshot=$snapshot.Replace($old,'if (false) // negative control: disable real budget authorization')}
 [IO.File]::WriteAllText("$build\snapshot-under-test.h",$snapshot,$utf8)
 Native $cl @('/nologo','/std:c++latest','/EHsc','/O2','/W3','/DNOMINMAX','/utf-8',('/I'+$feature),('/I'+$build),"$PSScriptRoot\mesh_shadow_budget_probe.cpp",("/Fe:$build\mesh_shadow_budget_probe.exe"),'/link','d3d11.lib','d3dcompiler.lib') 'probe-compile'
 $expected=0;if($NegativeControl){$expected=2}
 Native "$build\mesh_shadow_budget_probe.exe" @() 'probe' $expected
 if($NegativeControl){if(!([IO.File]::ReadAllText("$build\probe.stderr.log").Contains('under-budget candidate rejected'))){throw 'Negative control failed for wrong reason'}}
 Write-Output ([IO.File]::ReadAllText("$build\probe.stdout.log"))
} finally { $after=Snapshot 'sources-after';if($before -cne $after){throw 'Source drift; evidence invalid'} }
Write-Output "MESH_SHADOW_BUDGET_EVIDENCE=$build"
