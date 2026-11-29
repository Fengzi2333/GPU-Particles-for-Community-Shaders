param(
    [string]$Evidence = 'CommunityShaders\build\ALL\mesh-20261114\simulation-runtime01\run01',
    [string]$KernelEvidence = 'CommunityShaders\build\ALL\mesh-20261114\emit-sim01\run01'
)
$ErrorActionPreference = 'Stop'
$dir = Split-Path -Parent $MyInvocation.MyCommand.Path
$root = (Resolve-Path (Join-Path $dir '..\..')).Path
foreach ($name in @('Evidence','KernelEvidence')) {
    $value = Get-Variable $name -ValueOnly
    if (-not [IO.Path]::IsPathRooted($value)) { $value = Join-Path $root $value }
    $value = [IO.Path]::GetFullPath($value)
    if (-not $value.StartsWith($root + '\', [StringComparison]::OrdinalIgnoreCase)) { throw 'All evidence must remain inside workspace' }
    Set-Variable $name $value
}
if (Test-Path -LiteralPath $Evidence) { throw "Evidence run directory already exists: $Evidence" }
New-Item -ItemType Directory -Path $Evidence | Out-Null
$utf8 = New-Object Text.UTF8Encoding($false)
function Run-Native([string]$Program,[string[]]$Arguments,[string]$Stem) {
    $p = Start-Process -FilePath $Program -ArgumentList $Arguments -WorkingDirectory $Evidence -NoNewWindow -Wait -PassThru -RedirectStandardOutput "$Evidence\$Stem.stdout.txt" -RedirectStandardError "$Evidence\$Stem.stderr.txt"
    [IO.File]::WriteAllText("$Evidence\$Stem.exit.txt",[string]$p.ExitCode,$utf8)
    Write-Host "$Stem EXIT=$($p.ExitCode)"
    return $p.ExitCode
}
$result = -1
try {
    $shader = Join-Path $root 'CommunityShaders\features\GPUParticles\Shaders\GPUParticles'
    foreach ($name in @('EmitCS.hlsl','SimulateCS.hlsl','MeshState.hlsli','MeshUpdate.hlsli','GPUParticles.hlsli','CrossBillboard.hlsli')) {
        $now = (Get-FileHash -LiteralPath (Join-Path $shader $name) -Algorithm SHA256).Hash
        $then = (Get-FileHash -LiteralPath (Join-Path $KernelEvidence "sources\current\$name") -Algorithm SHA256).Hash
        if ($now -ne $then) { throw "Actual current shader changed since kernel evidence: $name; compile a fresh full-kernel run first" }
    }
    $now = (Get-FileHash -LiteralPath (Join-Path $root 'CommunityShaders\package\Shaders\Common\Random.hlsli') -Algorithm SHA256).Hash
    $then = (Get-FileHash -LiteralPath "$KernelEvidence\sources\current\Random.hlsli" -Algorithm SHA256).Hash
    if ($now -ne $then) { throw 'Random.hlsli changed since kernel compile' }
    Copy-Item -LiteralPath "$KernelEvidence\production_reject_emit_auxiliary_stride_before_states.bin" -Destination "$Evidence\original_stride32_states.bin"
    foreach ($stem in @('baseline_emit_default','baseline_sim_default','current_emit_mesh','current_sim_mesh')) {
        foreach ($suffix in @('.bin','.asm','_compile.stdout.txt','_compile.stderr.txt','_compile.exit.txt')) { Copy-Item -LiteralPath "$KernelEvidence\$stem$suffix" -Destination $Evidence }
    }
    New-Item -ItemType Directory -Path "$Evidence\sources" | Out-Null
    foreach ($name in @('GPUParticlesMeshSimulation.h','GPUParticlesMeshGpu.h','GPUParticlesMeshConfig.h','GPUParticlesMeshPaths.h','GPUParticlesCross.h','GPUParticlesMaterial.h','GPUParticlesRibbonBindings.h')) { Copy-Item -LiteralPath (Join-Path $root "CommunityShaders\src\Features\$name") -Destination "$Evidence\sources" }
    Copy-Item -LiteralPath (Join-Path $root 'CommunityShaders\src\Buffer.h'),(Join-Path $root 'CommunityShaders\src\Utils\D3D11ScopedBindings.h'),"$dir\mesh_emit_sim_probe.cpp","$dir\mesh_simulation_runtime_probe.cpp",$MyInvocation.MyCommand.Path -Destination "$Evidence\sources"
    Copy-Item -LiteralPath "$KernelEvidence\sources\current" -Destination "$Evidence\sources\kernel" -Recurse
    Get-ChildItem "$Evidence\sources" -Recurse -File | Get-FileHash -Algorithm SHA256 | Select-Object Path,Hash | Export-Csv "$Evidence\source_sha256.csv" -NoTypeInformation -Encoding UTF8
    [IO.File]::WriteAllText("$Evidence\contract.txt", "Production StateRuntime uses actual Buffer.h StructuredBuffer/ConstantBuffer wrappers and actual D3D11 WARP resources/kernels. Test linker resolves Util::CompileShader Data paths to the unchanged real production kernel DXBC from $KernelEvidence; Util::SetResourceName calls are recorded, not an independent debug-name implementation. Fault checkpoints inject exceptions after actual earlier resource creation/uploads; not a claim of reproducing real driver OOM/device-removal. Parent must hold production Ribbon ProducerBindings across the full update scope. CPU main generation64 and exact resource identity are validated; token32 is supplementary only. Foreign stride32 isolation replays original raw bytes, prebinds that foreign UAV, invokes production BindEmitter to replace u3 with owned state, verifies actual ID3D11Buffer::GetDesc stride48/identity, then executes real production Emit. Assertions compare main results bitwise against real baseline Emit, verify only the intended owned state slot changes, and require foreign buffer bytes unchanged. This is ownership/rebinding isolation, NOT external-admission rejection. Raw direct stride32 dispatch remains outside the shader guarantee and original failure evidence is retained separately. No main GPUParticles.cpp integration/game claim.`n", $utf8)
    $vs = 'C:\Program Files\Microsoft Visual Studio\18\Community'
    Import-Module (Join-Path $vs 'Common7\Tools\Microsoft.VisualStudio.DevShell.dll')
    Enter-VsDevShell -VsInstallPath $vs -SkipAutomaticLocation -DevCmdArguments '-arch=x64 -host_arch=x64' | Out-Null
    $code = Run-Native (Get-Command cl.exe).Source @('/nologo','/EHsc','/std:c++20','/O2','/W4','/WX','/fp:precise',('"'+$dir+'\mesh_simulation_runtime_probe.cpp"'),('/Fe:"'+$Evidence+'\mesh_simulation_runtime_probe.exe"'),'/link','d3d11.lib','d3dcompiler.lib','windowsapp.lib') 'runtime_host_compile'
    if ($code -ne 0) { throw 'Runtime W4/WX compilation failed' }
    $result = Run-Native "$Evidence\mesh_simulation_runtime_probe.exe" @(('"'+$Evidence+'"')) 'runtime_run'
} finally {
    Get-ChildItem $Evidence -File -Recurse | Where-Object { $_.Name -ne 'artifact_sha256.csv' } | Get-FileHash -Algorithm SHA256 | Select-Object Path,Hash | Export-Csv "$Evidence\artifact_sha256.csv" -NoTypeInformation -Encoding UTF8
}
if ($result -ne 0) { throw "Production StateRuntime probe failed (exit=$result); original evidence retained" }
Write-Host 'MESH_SIMULATION_RUNTIME_PROBE=PASS'
