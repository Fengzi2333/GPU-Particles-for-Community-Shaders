param([string]$Evidence = 'CommunityShaders\build\ALL\mesh-20261114\emit-sim01\run01')
$ErrorActionPreference = 'Stop'
$dir = Split-Path -Parent $MyInvocation.MyCommand.Path
$root = (Resolve-Path (Join-Path $dir '..\..')).Path
if (-not [IO.Path]::IsPathRooted($Evidence)) { $Evidence = Join-Path $root $Evidence }
$Evidence = [IO.Path]::GetFullPath($Evidence)
if (-not $Evidence.StartsWith($root + '\', [StringComparison]::OrdinalIgnoreCase)) { throw 'Evidence must be inside workspace' }
if (Test-Path -LiteralPath $Evidence) { throw "Evidence run path already exists: $Evidence" }
New-Item -ItemType Directory -Path $Evidence | Out-Null
$utf8 = New-Object Text.UTF8Encoding($false)
function Run-Native([string]$Program,[string[]]$Arguments,[string]$Stem) {
    $p = Start-Process -FilePath $Program -ArgumentList $Arguments -WorkingDirectory $Evidence -NoNewWindow -Wait -PassThru -RedirectStandardOutput "$Evidence\$Stem.stdout.txt" -RedirectStandardError "$Evidence\$Stem.stderr.txt"
    [IO.File]::WriteAllText("$Evidence\$Stem.exit.txt",[string]$p.ExitCode,$utf8)
    Write-Host "$Stem EXIT=$($p.ExitCode)"
    return $p.ExitCode
}
$current = Join-Path $root 'CommunityShaders'
$baseline = Join-Path $current 'build\ALL\mesh-20261114\baseline\CommunityShaders'
$fxc = 'C:\Program Files (x86)\Windows Kits\10\bin\10.0.26100.0\x64\fxc.exe'
$prod = -1; $negative = -1; $gate = $true
try {
    foreach ($tree in @('baseline','current')) {
        $path = if ($tree -eq 'baseline') { $baseline } else { $current }
        $snapshot = Join-Path $Evidence "sources\$tree"
        New-Item -ItemType Directory -Path $snapshot | Out-Null
        $names = @('EmitCS.hlsl','SimulateCS.hlsl','GPUParticles.hlsli','CrossBillboard.hlsli','Ribbon.hlsli')
        if ($tree -eq 'current') { $names += @('MeshState.hlsli','MeshUpdate.hlsli') }
        foreach ($name in $names) { Copy-Item -LiteralPath (Join-Path $path "features\GPUParticles\Shaders\GPUParticles\$name") -Destination $snapshot }
        Copy-Item -LiteralPath (Join-Path $path 'package\Shaders\Common\Random.hlsli') -Destination $snapshot
    }
    foreach ($name in @('GPUParticlesMeshGpu.h','GPUParticlesMeshConfig.h','GPUParticlesMeshPaths.h','GPUParticlesMaterial.h','GPUParticlesCross.h')) { Copy-Item -LiteralPath (Join-Path $current "src\Features\$name") -Destination "$Evidence\sources\current" }
    Copy-Item -LiteralPath "$dir\mesh_emit_sim_probe.cpp",$MyInvocation.MyCommand.Path -Destination "$Evidence\sources"
    Get-ChildItem "$Evidence\sources" -File -Recurse | Get-FileHash -Algorithm SHA256 | Select-Object Path,Hash | Export-Csv "$Evidence\source_sha256.csv" -NoTypeInformation -Encoding UTF8
    $variants = @(@('emit_default','EmitCS',''),@('emit_cross','EmitCS','GPUPARTICLES_CROSS_BILLBOARD'),@('emit_ribbon','EmitCS','GPUPARTICLES_RIBBON_CHAIN'),@('sim_default','SimulateCS',''),@('sim_cross','SimulateCS','GPUPARTICLES_CROSS_BILLBOARD'))
    foreach ($tree in @('baseline','current')) {
        $path = if ($tree -eq 'baseline') { $baseline } else { $current }
        foreach ($v in $variants) {
            $stem = "$tree`_$($v[0])"
            $arguments = @('/nologo','/T','cs_5_0','/E','main','/O3','/Ges','/Gis','/Vi','/I',('"'+$path+'\features\GPUParticles\Shaders"'),'/I',('"'+$path+'\package\Shaders"'),'/Fo',('"'+$Evidence+'\'+$stem+'.bin"'),'/Fc',('"'+$Evidence+'\'+$stem+'.asm"'))
            if ($v[2]) { $arguments += @('/D',($v[2]+'=1')) }
            $arguments += '"'+$path+'\features\GPUParticles\Shaders\GPUParticles\'+$v[1]+'.hlsl"'
            $code = Run-Native $fxc $arguments "$stem`_compile"
            if ($code -ne 0) { throw "$stem compilation failed" }
        }
    }
    $records = foreach ($v in $variants) {
        $old = Get-FileHash -LiteralPath "$Evidence\baseline_$($v[0]).bin" -Algorithm SHA256
        $new = Get-FileHash -LiteralPath "$Evidence\current_$($v[0]).bin" -Algorithm SHA256
        $equal = $old.Hash -eq $new.Hash
        if (-not $equal) { $gate = $false }
        Write-Host "DXBC_GATE $($v[0]) EQUAL=$equal"
        [PSCustomObject]@{Variant=$v[0];BaselineSHA256=$old.Hash;CurrentSHA256=$new.Hash;ByteIdentical=$equal}
    }
    $records | Export-Csv "$Evidence\old_dxbc_gate.csv" -NoTypeInformation -Encoding UTF8
    foreach ($stage in @('emit','sim')) {
        $name = if ($stage -eq 'emit') { 'EmitCS' } else { 'SimulateCS' }
        $code = Run-Native $fxc @('/nologo','/T','cs_5_0','/E','main','/O3','/Ges','/Gis','/Vi','/D','GPUPARTICLES_MESH=1','/I',('"'+$current+'\features\GPUParticles\Shaders"'),'/I',('"'+$current+'\package\Shaders"'),'/Fo',('"'+$Evidence+'\current_'+$stage+'_mesh.bin"'),'/Fc',('"'+$Evidence+'\current_'+$stage+'_mesh.asm"'),('"'+$current+'\features\GPUParticles\Shaders\GPUParticles\'+$name+'.hlsl"')) "current_$stage`_mesh_compile"
        if ($code -ne 0) { throw "Mesh $stage compilation failed" }
    }
    $emitSource = [IO.File]::ReadAllText((Join-Path $current 'features\GPUParticles\Shaders\GPUParticles\EmitCS.hlsl'))
    $mutant = $emitSource.Replace('if (!GPUParticles_MeshCanUpdate(emitter, GPUParticles_FrameIndex, meshMainCount, meshFreeCount, meshCounterCount)) return;', 'if (false) return;')
    if ($emitSource -eq $mutant) { throw 'Pre-acquire negative mutation anchor missing' }
    New-Item -ItemType Directory -Path "$Evidence\negative\GPUParticles" | Out-Null
    [IO.File]::WriteAllText("$Evidence\negative\GPUParticles\EmitCS.hlsl",$mutant,$utf8)
    $code = Run-Native $fxc @('/nologo','/T','cs_5_0','/E','main','/O3','/Ges','/Gis','/Vi','/D','GPUPARTICLES_MESH=1','/I',('"'+$current+'\features\GPUParticles\Shaders"'),'/I',('"'+$current+'\package\Shaders"'),'/Fo',('"'+$Evidence+'\negative_emit_mesh.bin"'),'/Fc',('"'+$Evidence+'\negative_emit_mesh.asm"'),('"'+$Evidence+'\negative\GPUParticles\EmitCS.hlsl"')) 'negative_emit_mesh_compile'
    if ($code -ne 0) { throw 'Negative mutant failed to compile' }
    $vs = 'C:\Program Files\Microsoft Visual Studio\18\Community'
    Import-Module (Join-Path $vs 'Common7\Tools\Microsoft.VisualStudio.DevShell.dll')
    Enter-VsDevShell -VsInstallPath $vs -SkipAutomaticLocation -DevCmdArguments '-arch=x64 -host_arch=x64' | Out-Null
    $cl = (Get-Command cl.exe).Source
    $code = Run-Native $cl @('/nologo','/EHsc','/std:c++20','/O2','/W4','/WX','/fp:precise',('"'+$dir+'\mesh_emit_sim_probe.cpp"'),('/Fe:"'+$Evidence+'\mesh_emit_sim_probe.exe"'),'/link','d3d11.lib','d3dcompiler.lib') 'host_compile'
    if ($code -ne 0) { throw 'W4/WX host compilation failed' }
    $prod = Run-Native "$Evidence\mesh_emit_sim_probe.exe" @(('"'+$Evidence+'"'),'production') 'production_run'
    $negative = Run-Native "$Evidence\mesh_emit_sim_probe.exe" @(('"'+$Evidence+'"'),'negative') 'negative_run'
} finally {
    Get-ChildItem $Evidence -File -Recurse | Where-Object { $_.Name -ne 'artifact_sha256.csv' } | Get-FileHash -Algorithm SHA256 | Select-Object Path,Hash | Export-Csv "$Evidence\artifact_sha256.csv" -NoTypeInformation -Encoding UTF8
}
if (-not $gate) { throw 'Old-path DXBC gate failed; see old_dxbc_gate.csv' }
if ($prod -ne 0) { throw "Production full-kernel assertions failed (exit=$prod); original logs/raw retained" }
if ($negative -ne 2) { throw "Compiled pre-acquire guard bypass was not rejected (exit=$negative)" }
Write-Host 'MESH_EMIT_SIM_KERNEL_GUARANTEE_GROUP=PASS; five old DXBCs identical; compiled negative rejected. Raw stride32 dispatch remains a separately reported CPU-admission precondition, NOT an all-entry-points pass.'
