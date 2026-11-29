param([ValidatePattern('\A[A-Za-z0-9][A-Za-z0-9_-]{0,63}\z')][string]$Label = ('run-' + [DateTime]::UtcNow.ToString('yyyyMMdd-HHmmss-fff')))
$ErrorActionPreference = 'Stop'
$dir = $PSScriptRoot
$root = (Resolve-Path (Join-Path $dir '..\..')).Path
$build = Join-Path $root "CommunityShaders\build\ALL\mesh-20261114\lifecycle-contract01\$Label"
if (Test-Path -LiteralPath $build) { throw 'New run required' }
$cursor = $build
while ($cursor) { if (Test-Path -LiteralPath $cursor) { if ((Get-Item -LiteralPath $cursor).Attributes -band [IO.FileAttributes]::ReparsePoint) { throw 'Reparse output ancestor rejected' } }; $cursor = Split-Path -Parent $cursor }
New-Item -ItemType Directory -Path $build | Out-Null
$utf8 = New-Object Text.UTF8Encoding($false)
# Wait for the native PID only; no unsupported compiler flags or vctip descendant wait.
function Native([string]$Program,[string[]]$Arguments,[string]$Stage) {
 $quoted = ($Arguments | ForEach-Object { '"' + [regex]::Replace([regex]::Replace($_, '(\\*)"', '$1$1\"'), '(\\+)$', '$1$1') + '"' }) -join ' '
 $options = @{FilePath=$Program;WorkingDirectory=$build;NoNewWindow=$true;PassThru=$true;RedirectStandardOutput="$build\$Stage.stdout.txt";RedirectStandardError="$build\$Stage.stderr.txt"}
 if ($quoted.Length) { $options.ArgumentList=$quoted }
 [IO.File]::WriteAllText("$build\$Stage.command.txt",$Program+"`n"+($Arguments -join "`n"),$utf8)
 $p=Start-Process @options
 $handle=$p.Handle; $p.WaitForExit(); $p.Refresh()
 [IO.File]::WriteAllText("$build\$Stage.exit.txt",[string]$p.ExitCode,$utf8)
 Write-Host "$Stage EXIT=$($p.ExitCode)"
 return $p.ExitCode
}
$protected = @((Join-Path $root 'CommunityShaders\src\Features\GPUParticles.cpp'),(Join-Path $root 'CommunityShaders\src\Features\GPUParticles.h'),(Join-Path $root 'CommunityShaders\src\Buffer.h'))
$protected += @(Get-ChildItem "$root\CommunityShaders\src\Features\GPUParticlesMesh*" -File | ForEach-Object FullName)
$protected += @(Get-ChildItem "$root\CommunityShaders\features\GPUParticles\Shaders\GPUParticles" -File | ForEach-Object FullName)
$protected += @('mesh_render_probe.cpp','mesh_simulation_runtime_probe.cpp','mesh_emit_sim_probe.cpp','particle_frame_lifecycle_probe.cpp','run_particle_frame_lifecycle_probe.ps1','mesh_nif_probe.cpp','mesh_loader_probe.cpp','mesh_integration_probe.cpp' | ForEach-Object { Join-Path $dir $_ })
$protected += @(Get-ChildItem "$root\CommunityShaders\package\Shaders\Common" -File -Recurse | ForEach-Object FullName)
$protected += @(Get-ChildItem "$dir\mesh_lifecycle_contract_*" -File | ForEach-Object FullName)
$protected += $MyInvocation.MyCommand.Path
function Snapshot([string]$name) { $text=($protected | Sort-Object -Unique | ForEach-Object { (Get-FileHash -LiteralPath $_ -Algorithm SHA256).Hash+'  '+$_.Substring($root.Length+1) }) -join "`n";[IO.File]::WriteAllText("$build\$name.sha256.txt",$text,$utf8);return $text }
$before=Snapshot 'sources-before'
try {
 New-Item -ItemType Directory "$build\sources" | Out-Null
 foreach($file in $protected){if($file.StartsWith("$root\CommunityShaders\src\")){Copy-Item -LiteralPath $file -Destination "$build\sources"}}
 Copy-Item "$dir\mesh_lifecycle_contract_*",$MyInvocation.MyCommand.Path -Destination "$build\sources"
 $integration=Join-Path $root 'CommunityShaders\build\ALL\mesh-20261114\integration01\behavior04'
 $kernel=Join-Path $root 'CommunityShaders\build\ALL\mesh-20261114\emit-sim01\run01'
 # Reuse unchanged previously compiled production DXBC. All current GPU-particle/Common inputs must match its source snapshot.
 foreach($pair in @(@("$root\CommunityShaders\features\GPUParticles\Shaders\GPUParticles","$integration\sources\GPUParticles"),@("$root\CommunityShaders\package\Shaders\Common","$integration\sources\Common"))){
  foreach($f in Get-ChildItem -LiteralPath $pair[0] -Recurse -File){$relative=$f.FullName.Substring($pair[0].Length+1);$old=Join-Path $pair[1] $relative;if((Get-FileHash $f.FullName).Hash -ne (Get-FileHash $old).Hash){throw "VS source drift: $relative"}}
 }
 Copy-Item "$integration\vs-sorted.bin","$integration\native-exits.log","$integration\vertex-compile.command.txt" -Destination $build
 if ([IO.File]::ReadAllText("$integration\native-exits.log") -notmatch '(?m)^vertex-compile=0\s*$') { throw 'No prior successful vertex compilation exit' }
 $fxc='C:\Program Files (x86)\Windows Kits\10\bin\10.0.26100.0\x64\fxc.exe'
 foreach($stage in @('emit','sim')) { foreach($variant in @('default','mesh')) {
  $stem=if($variant -eq 'mesh'){"current_${stage}_mesh"}else{"baseline_${stage}_default"}
  $file=if($stage -eq 'emit'){'EmitCS.hlsl'}else{'SimulateCS.hlsl'}
  $arguments=@('/nologo','/Ges','/T','cs_5_0','/E','main','/I',"$root\CommunityShaders\features\GPUParticles\Shaders",'/I',"$root\CommunityShaders\package\Shaders",'/Fo',"$build\$stem.bin",'/Fc',"$build\$stem.asm")
  if($variant -eq 'mesh'){$arguments+=@('/D','GPUPARTICLES_MESH=1')};$arguments+="$root\CommunityShaders\features\GPUParticles\Shaders\GPUParticles\$file"
  if((Native $fxc $arguments "${stem}_compile") -ne 0){throw 'Current targeted kernel compile failed'}
 }}
 Copy-Item "$kernel\production_reject_emit_auxiliary_stride_before_states.bin" "$build\original_stride32_states.bin"
 if((Native (Get-Command python).Source @("$dir\mesh_lifecycle_contract_extract.py",$root,$build) 'extract') -ne 0){throw 'Extraction failed'}
 $vs='C:\Program Files\Microsoft Visual Studio\18\Community';Import-Module "$vs\Common7\Tools\Microsoft.VisualStudio.DevShell.dll";Enter-VsDevShell -VsInstallPath $vs -SkipAutomaticLocation -DevCmdArguments '-arch=x64 -host_arch=x64' | Out-Null
 $cl=(Get-Command cl.exe).Source
 $common=@('/nologo','/std:c++latest','/EHsc','/W4','/WX','/O2',"/I$build")
 $assets=$common+@('/DGPUPARTICLES_MESH_LOADER_OFFLINE',"$dir\mesh_lifecycle_contract_assets.cpp","$dir\mesh_lifecycle_contract_loader.cpp","/Fe:$build\assets.exe",'/link','d3d11.lib','d3dcompiler.lib')
 if((Native $cl $assets 'assets-compile') -ne 0){throw 'Assets compile failed'}
 if((Native "$build\assets.exe" @($build) 'assets') -ne 0){throw 'Assets behavior RED'}
 $assetsNegative=$common+@('/DGPUPARTICLES_MESH_LOADER_OFFLINE','/DCONTRACT_NEGATIVE_DOUBLE_FLIP',"$dir\mesh_lifecycle_contract_assets.cpp","$dir\mesh_lifecycle_contract_loader.cpp","/Fe:$build\assets-negative.exe",'/link','d3d11.lib','d3dcompiler.lib')
 if((Native $cl $assetsNegative 'assets-negative-compile') -ne 0){throw 'Negative compile is not behavioral rejection'}
 New-Item -ItemType Directory "$build\negative-assets" | Out-Null;Copy-Item "$build\vs-sorted.bin" "$build\negative-assets"
 if((Native "$build\assets-negative.exe" @("$build\negative-assets") 'assets-negative') -ne 1 -or [IO.File]::ReadAllText("$build\assets-negative.stderr.txt") -notmatch 'ASSET_CONTRACT_FAIL actual='){throw 'Double-flip negative must fail a numeric assertion (exit1), not crash/compile failure'}
 $gate=$common+@("$dir\mesh_lifecycle_contract_gate.cpp","/Fe:$build\gate.exe",'/link','d3d11.lib','d3dcompiler.lib','windowsapp.lib')
 if((Native $cl $gate 'gate-compile') -ne 0){throw 'Gate compile failed'}
 if((Native "$build\gate.exe" @($build) 'gate') -ne 0){throw 'Gate behavior RED'}
 Copy-Item "$build\mesh_lifecycle_contract_control.h" "$build\mesh_lifecycle_contract_control_original.h"
 Copy-Item "$build\mesh_lifecycle_contract_control_negative.h" "$build\mesh_lifecycle_contract_control.h" -Force
 $gateNegative=$common+@("$dir\mesh_lifecycle_contract_gate.cpp","/Fe:$build\gate-negative.exe",'/link','d3d11.lib','d3dcompiler.lib','windowsapp.lib')
 if((Native $cl $gateNegative 'gate-negative-compile') -ne 0){throw 'Gate negative did not compile'}
 New-Item -ItemType Directory "$build\negative-gate" | Out-Null
 Copy-Item "$build\*.bin" "$build\negative-gate"
 if((Native "$build\gate-negative.exe" @("$build\negative-gate") 'gate-negative') -ne 1 -or [IO.File]::ReadAllText("$build\gate-negative.stderr.txt") -notmatch 'GATE_CONTRACT_FAIL duplicate Early/Late/multiview must not dispatch'){throw 'Once-gate negative must fail duplicate-dispatch assertion (exit1)'}
 Copy-Item "$build\mesh_lifecycle_contract_control_original.h" "$build\mesh_lifecycle_contract_control.h" -Force
 [IO.File]::WriteAllText("$build\result.txt","Asset and actual main Early/Ensure/Advance/pause/Reset + Integration PrepareMeshFrame/MeshReady extraction PASS. Original 81 StateRuntime assertions retained/executed. Double-flip and production once-gate negative controls compiled and behavior-rejected. Same-capacity reload executes actual LoadEmitters invalidation prefix and real next-frame main Advance/Integration/StateRuntime. Remaining gap: replacement preparation is an external resource-admission boundary, not full LoadEmitters INI/asset body or MainRuntime configuration reload (asynchronous game loader/atlas/shared point-shadow budgets/query retirement require additional real owners). Complete Draw multiview plumbing/game Demand not tested; repeated phase calls are tested. Current EmitCS X4000 warnings retained, not suppressed. No game, deployment or full matrix claim.",$utf8)
} finally {
 $after=Snapshot 'sources-after'
 Get-ChildItem $build -File -Recurse | Where-Object Name -ne 'artifact_sha256.csv' | Get-FileHash -Algorithm SHA256 | Select-Object Path,Hash | Export-Csv "$build\artifact_sha256.csv" -NoTypeInformation -Encoding UTF8
 if($before -cne $after){throw 'Production/old test source drift; new run required'}
}
Write-Host "MESH_LIFECYCLE_CONTRACT_EVIDENCE=$build"
