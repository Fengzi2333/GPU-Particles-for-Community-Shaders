param([ValidatePattern('\A[A-Za-z0-9][A-Za-z0-9_-]{0,63}\z')][string]$Run=('draw-'+[DateTime]::UtcNow.ToString('yyyyMMdd-HHmmss-fff')))
$ErrorActionPreference='Stop'
$root=(Resolve-Path (Join-Path $PSScriptRoot '..\..')).Path
$out=Join-Path $root "CommunityShaders\build\ALL\mesh-20261114\draw-contract01\$Run"
if(Test-Path -LiteralPath $out){throw 'Refusing existing run'}
for($ancestor=Get-Item -LiteralPath (Join-Path $root 'CommunityShaders\build\ALL');$ancestor;$ancestor=$ancestor.Parent){if($ancestor.Attributes -band [IO.FileAttributes]::ReparsePoint){throw 'Reparse ancestor'}}
New-Item -ItemType Directory -Path $out | Out-Null
$utf8=New-Object Text.UTF8Encoding($false)
$paths=@('CommunityShaders\src\Features\GPUParticles.cpp','CommunityShaders\src\Features\GPUParticlesCrossBindings.h','CommunityShaders\src\Features\GPUParticlesMeshDrawBindings.h','CommunityShaders\src\Features\GPUParticlesMeshIntegration.h','CommunityShaders\src\Features\GPUParticlesMeshGpu.h','tools\gpuparticles-regression\mesh_render_probe.cpp','tools\gpuparticles-regression\mesh_render_ps_probe.cpp','tools\gpuparticles-regression\mesh_integration_probe.cpp','tools\gpuparticles-regression\mesh_render_ps_fixture.hlsl','tools\gpuparticles-regression\mesh_draw_contract_guard.cpp','tools\gpuparticles-regression\mesh_draw_contract_pixel.cpp','tools\gpuparticles-regression\run_mesh_draw_contract_probe.ps1')
$paths+=@('CommunityShaders\src\Features\GPUParticlesMeshLightingSources.h','CommunityShaders\src\Features\GPUParticlesMeshConfig.h','CommunityShaders\src\Features\GPUParticlesCross.h','CommunityShaders\src\Features\GPUParticlesMaterial.h','CommunityShaders\src\Features\GPUParticlesMeshPaths.h')
$paths+=@(Get-ChildItem -LiteralPath "$root\CommunityShaders\features\GPUParticles\Shaders\GPUParticles" -File | ForEach-Object {$_.FullName.Substring($root.Length+1)})
function Snapshot([string]$name){$text=(($paths|Sort-Object -Unique|ForEach-Object {"$((Get-FileHash -Algorithm SHA256 -LiteralPath (Join-Path $root $_)).Hash)  $_"}) -join "`n")+"`n";[IO.File]::WriteAllText("$out\$name.sha256.txt",$text,$utf8);return $text}
$before=Snapshot 'source-before'
function Native([string]$exe,[string[]]$a,[string]$stage,[int]$expected=0){
 $quoted=($a|ForEach-Object {'"'+[regex]::Replace([regex]::Replace($_,'(\\*)"','$1$1\"'),'(\\+)$','$1$1')+'"'}) -join ' '
 [IO.File]::WriteAllText("$out\$stage.command.txt",$exe+"`n"+($a -join "`n"),$utf8)
 $start=@{FilePath=$exe;WorkingDirectory=$out;NoNewWindow=$true;PassThru=$true;RedirectStandardOutput="$out\$stage.stdout.log";RedirectStandardError="$out\$stage.stderr.log"}
 if($quoted){$start.ArgumentList=$quoted}
 $p=Start-Process @start
 # Capture native handle before waiting: PS5.1 may otherwise expose a null ExitCode.
 $handle=$p.Handle
 # Wait only for cl.exe itself, never its vctip descendant.
 $p.WaitForExit();$p.Refresh();$exit=$p.ExitCode
 [IO.File]::AppendAllText("$out\native-exits.log","$stage=$exit expected=$expected`n",$utf8);Write-Output "$stage=$exit expected=$expected"
 if($exit -ne $expected){throw "$stage unexpected exit; evidence $out"}
}
$vs='C:\Program Files\Microsoft Visual Studio\18\Community'
Import-Module (Join-Path $vs 'Common7\Tools\Microsoft.VisualStudio.DevShell.dll')
Enter-VsDevShell -VsInstallPath $vs -SkipAutomaticLocation -DevCmdArguments '-arch=x64 -host_arch=x64' | Out-Null
$cl=(Get-Command cl.exe).Source
$fxc='C:\Program Files (x86)\Windows Kits\10\bin\10.0.26100.0\x64\fxc.exe'
try{
 New-Item -ItemType Directory "$out\sources" | Out-Null
 Copy-Item "$root\CommunityShaders\features\GPUParticles\Shaders\GPUParticles" "$out\sources\GPUParticles" -Recurse
 Copy-Item "$root\CommunityShaders\package\Shaders\Common" "$out\sources\Common" -Recurse
 Copy-Item "$root\CommunityShaders\build\ALL\aio\Shaders" "$out\sources\aio" -Recurse
 foreach($feature in @('Dynamic Cubemaps','Exponential Height Fog','IBL','Skylighting','Light Limit Fix','Inverse Square Lighting','Volumetric Shadows')){Copy-Item "$root\CommunityShaders\features\$feature\Shaders\*" "$out\sources" -Recurse -Force}
 foreach($path in $paths){$dest=Join-Path "$out\source-snapshot" $path;New-Item -ItemType Directory -Force (Split-Path $dest) | Out-Null;Copy-Item -LiteralPath (Join-Path $root $path) -Destination $dest}
 $production=[IO.File]::ReadAllText("$root\CommunityShaders\src\Features\GPUParticles.cpp")
 $begin=$production.IndexOf('D3D11_BLEND_DESC blendDesc{};');$end=$production.IndexOf('premultipliedBlendState.put()', $begin)
 if($begin -lt 0 -or $end -lt 0){throw 'Production blend extraction boundary missing'}
 $blend=$production.Substring($begin,$end-$begin)
 $assign=@([regex]::Matches($blend,'(?m)^\s*blendDesc\.RenderTarget\[0\]\.[^;]+;')|ForEach-Object {$_.Value.Trim()})
 if($assign.Count -ne 9){throw "Production blend assignments changed: $($assign.Count)"}
 $header="// Exact assignments extracted from GPUParticles.cpp; mode 0 Additive, 1 Alpha, 2 Premultiplied.`ninline D3D11_BLEND_DESC ProductionBlend(unsigned mode){D3D11_BLEND_DESC blendDesc{};`n"+($assign[0..7] -join "`n")+"`nif(mode!=0){"+$assign[8]+"}return blendDesc;}"+"`n"
 [IO.File]::WriteAllText("$out\mesh_draw_contract_blend.generated.h",$header,$utf8)
 $shaderArgs=@('/nologo','/T','ps_5_0','/E','main','/D','PSHADER=1','/I',"$out\sources",'/I',"$out\sources\aio")
 Native $fxc ($shaderArgs+@('/Fo',"$out\mesh-ps.bin","$out\sources\GPUParticles\MeshRenderPS.hlsl")) 'production-PS-compile'
 Native $fxc @('/nologo','/T','vs_5_0','/E','main','/I',"$out\sources",'/Fo',"$out\fixture-vs.bin","$PSScriptRoot\mesh_render_ps_fixture.hlsl") 'fixture-VS-compile'
 $hostArgs=@('/nologo','/std:c++20','/EHsc','/O2','/fp:precise','/W3',"/I$out")
 Native $cl ($hostArgs+@("$PSScriptRoot\mesh_draw_contract_guard.cpp","/Fe:$out\guard.exe",'/link','d3d11.lib','d3dcompiler.lib')) 'guard-host-compile'
 Native $cl ($hostArgs+@("$PSScriptRoot\mesh_draw_contract_pixel.cpp","/Fe:$out\pixel.exe",'/link','d3d11.lib','d3dcompiler.lib')) 'pixel-host-compile'
 Native "$out\guard.exe" @($out) 'guard-behavior'
 Native "$out\pixel.exe" @("$out\mesh-ps.bin",$out) 'pixel-behavior'
 # Only evidence-local copies are mutated. Each negative must compile and reach behavioral rejection (exit 2).
 $guardSource=[IO.File]::ReadAllText("$root\CommunityShaders\src\Features\GPUParticlesMeshDrawBindings.h")
 $guardSource=$guardSource.Replace('#include "GPUParticlesCrossBindings.h"','#include "'+("$root\CommunityShaders\src\Features\GPUParticlesCrossBindings.h" -replace '\\','/')+'"')
 if(-not $guardSource.Contains('context->IASetInputLayout(layout);')){throw 'Guard negative mutation missing'}
 $guardSource=$guardSource.Replace('context->IASetInputLayout(layout);','/* negative control: omit input-layout restore */')
 [IO.File]::WriteAllText("$out\mesh_draw_contract_guard_negative.h",$guardSource,$utf8)
 $hostArgsSource=[IO.File]::ReadAllText("$PSScriptRoot\mesh_draw_contract_guard.cpp").Replace('#include "../../CommunityShaders/src/Features/GPUParticlesMeshDrawBindings.h"','#include "mesh_draw_contract_guard_negative.h"')
 [IO.File]::WriteAllText("$out\mesh_draw_contract_guard_negative.cpp",$hostArgsSource,$utf8)
 Native $cl ($hostArgs+@("/I$PSScriptRoot","$out\mesh_draw_contract_guard_negative.cpp","/Fe:$out\guard-negative.exe",'/link','d3d11.lib','d3dcompiler.lib')) 'guard-negative-compile'
 New-Item -ItemType Directory "$out\negative-guard" | Out-Null
 Native "$out\guard-negative.exe" @("$out\negative-guard") 'guard-negative-behavior' 2
 $psPath="$out\sources\GPUParticles\MeshRenderPS.hlsl";$psSource=[IO.File]::ReadAllText($psPath)
 if(-not $psSource.Contains('return float4(color*opacity,opacity)*fade;')){throw 'Pixel negative mutation missing'}
 [IO.File]::WriteAllText("$out\sources\GPUParticles\MeshDrawContractNegativePS.hlsl",$psSource.Replace('return float4(color*opacity,opacity)*fade;','return float4(color*opacity,opacity)*fade*fade;'),$utf8)
 Native $fxc ($shaderArgs+@('/Fo',"$out\mesh-ps-negative.bin","$out\sources\GPUParticles\MeshDrawContractNegativePS.hlsl")) 'pixel-negative-compile'
 New-Item -ItemType Directory "$out\negative-pixel" | Out-Null
 Copy-Item "$out\fixture-vs.bin" "$out\negative-pixel\fixture-vs.bin"
 Native "$out\pixel.exe" @("$out\mesh-ps-negative.bin","$out\negative-pixel") 'pixel-negative-behavior' 2
 [IO.File]::WriteAllText("$out\scope.txt",@'
Scope: actual production MeshRenderPS, exact production blend assignments, actual MainDrawBindings + nested Cross DrawBindings. WARP debug layer required. G4/AC9: 24 Unlit numerical cases, nonzero partial near+soft fade, fog off/on, light publication valid/invalid, nonneutral L4 valid/invalid; real opacity texture; depth SRV + active read-only DSV, rejection control; PBR T=.25 positive control. Alpha and Premultiplied use host ONE/INV_SRC_ALPHA (same production mapping), NOT hypothetical SRC_ALPHA.
AC11: each Get* entry in all guard-owned ranges compared after real guard destruction, all nonempty/nondefault sentinels including VS/PS/GS/HS/DS dynamic linkage, input layout, topology, samplers and rasterizer. Normal/unwind/temporary SRV alias -> subsequent UAV bind. No replacement guard, no mock main draw.
Boundaries: not full GPUParticles::Draw/DrawMeshGroup execution, not MeshPixelBindings publication guard, not outer OM/viewport guard, not exception thrown by real GPU allocation/Map, not same-resource UAV initially active at guard entry (owned by outer pass), not shader feature matrix, not game/MO2/deployment/performance. Tests exercise real narrow guard independently of indirect draw. Evidence does not claim those excluded boundaries passed.
Negative controls: successfully compiled omitted-layout-restore guard and double-fade production-PS COPY; each must fail real behavior with exit 2.
'@,$utf8)
 Get-ChildItem "$out\sources" -Recurse -File | Get-FileHash -Algorithm SHA256 | Export-Csv "$out\shader-source-sha256.csv" -NoTypeInformation -Encoding UTF8
 Write-Output "MESH_DRAW_CONTRACT=PASS EVIDENCE=$out"
}finally{$after=Snapshot 'source-after';if($before -cne $after){throw 'Source drift: evidence cannot be accepted'}}
