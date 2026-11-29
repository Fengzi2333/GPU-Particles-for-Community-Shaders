param([Parameter(Mandatory=$true)][string]$OutputDirectory)
$ErrorActionPreference='Stop'
. "$PSScriptRoot\legacy_regression_paths.ps1"
$workspaceRoot=[IO.Path]::GetFullPath((Join-Path $PSScriptRoot '..\..'))
$allowed=Join-Path $workspaceRoot 'CommunityShaders\build\ALL\mesh-20261114\legacy-regression01'
$output=Assert-LegacyRegressionDirectory $OutputDirectory $allowed
if(Test-Path -LiteralPath $output){throw 'Diagnostic evidence already exists'}
New-Item -ItemType Directory -Path $output | Out-Null
$baseline=Join-Path $workspaceRoot 'CommunityShaders\build\ALL\mesh-20261114\baseline'
$manifest=ConvertFrom-Json ([IO.File]::ReadAllText("$workspaceRoot\CommunityShaders\build\ALL\l4-consumption\baseline-task2a-manifest.json"))
$features=@($manifest.PSObject.Properties.Name | Where-Object {$_ -match '^CommunityShaders/features/.+/Shaders/'} | ForEach-Object {($_ -split '/Shaders/')[0]+'/Shaders'} | Sort-Object -Unique)
$paths=@('tools/gpuparticles-regression/transmittance_scattering_probe.cpp','tools/gpuparticles-regression/transmittance_scattering_probe.hlsl','CommunityShaders/features/Effects11/Shaders/Effects11/ApplyVolumetricRaysPS.hlsl','CommunityShaders/package/Shaders/Common/Random.hlsli','CommunityShaders/package/Shaders/Common/GPUParticlesTransmittance.hlsli','CommunityShaders/package/Shaders/Common/GPUParticlesTransmittanceQuery.hlsli','CommunityShaders/features/Cloud Shadows/Shaders/CloudShadows/CloudShadows.hlsli')
function Identity([string]$SourceRoot) {
    foreach($relative in $paths){$hash=Get-FileHash -Algorithm SHA256 -LiteralPath (Join-Path $SourceRoot $relative);[PSCustomObject]@{Relative=$relative;Hash=$hash.Hash}}
}
$before=@(Identity $workspaceRoot);$frozen=@(Identity $baseline)
[PSCustomObject]@{Current=$before;DirtyBaseline=$frozen;Diagnostic=(Get-FileHash -Algorithm SHA256 -LiteralPath $PSCommandPath).Hash} | ConvertTo-Json -Depth 5 | Out-File "$output\source-before.json" -Encoding utf8
$vs='C:\Program Files\Microsoft Visual Studio\18\Community'
Import-Module "$vs\Common7\Tools\Microsoft.VisualStudio.DevShell.dll"
Enter-VsDevShell -VsInstallPath $vs -SkipAutomaticLocation -DevCmdArguments '-arch=x64 -host_arch=x64' | Out-Null
$results=@()
try {
    Invoke-LegacyRegressionEnvironment $output {
        foreach($case in @(@{Name='current';Source=$workspaceRoot},@{Name='dirty-baseline';Source=$baseline})) {
            $directory=Join-Path $output $case.Name
            New-Item -ItemType Directory -Path $directory | Out-Null
            Push-Location $directory
            try {
                $ErrorActionPreference='Continue'
                $compile=@(& cl.exe /nologo /EHsc /std:c++17 /W4 /WX /O2 (Join-Path $case.Source 'tools/gpuparticles-regression/transmittance_scattering_probe.cpp') "/Fe:$directory\scattering.exe" /link d3d11.lib d3dcompiler.lib dxguid.lib 2>&1)
                $compileExit=$LASTEXITCODE
                $ErrorActionPreference='Stop'
                $compile | ForEach-Object {$_.ToString()} | Out-File "$directory\host-compile.log" -Encoding utf8
                $compileExit | Out-File "$directory\host-compile.exit.txt" -Encoding utf8
                if($compileExit -ne 0){throw 'Diagnostic original host failed compilation'}
                $arguments=@('/nologo','/Ges','/O3','/Gis','/Vi','/T','ps_5_0','/E','probeMain','/I',(Join-Path $case.Source 'CommunityShaders/package/Shaders'))
                foreach($feature in $features){$arguments+=@('/I',(Join-Path $case.Source $feature))}
                $arguments+=@('/D','PROBE_APPLY','/D','CLOUD_SHADOWS','/D','PSHADER','/Fo',"$directory\apply-spatial.bin",(Join-Path $case.Source 'tools/gpuparticles-regression/transmittance_scattering_probe.hlsl'))
                $arguments | ConvertTo-Json | Out-File "$directory\fxc-arguments.json" -Encoding utf8
                $ErrorActionPreference='Continue'
                $shader=@(& 'C:\Program Files (x86)\Windows Kits\10\bin\10.0.26100.0\x64\fxc.exe' @arguments 2>&1)
                $shaderExit=$LASTEXITCODE
                $ErrorActionPreference='Stop'
                $shader | ForEach-Object {$_.ToString()} | Out-File "$directory\shader-compile.log" -Encoding utf8
                $shaderExit | Out-File "$directory\shader-compile.exit.txt" -Encoding utf8
                if($shaderExit -ne 0){throw 'Diagnostic original shader failed compilation'}
                $ErrorActionPreference='Continue'
                $run=@(& "$directory\scattering.exe" "$directory\apply-spatial.bin" apply-spatial 2>&1)
                $runExit=$LASTEXITCODE
                $ErrorActionPreference='Stop'
                $run | ForEach-Object {$_.ToString()} | Out-File "$directory\runtime.log" -Encoding utf8
                $runExit | Out-File "$directory\runtime.exit.txt" -Encoding utf8
                $script:results+=[PSCustomObject]@{Case=$case.Name;CompileExit=$compileExit;ShaderExit=$shaderExit;RuntimeExit=$runExit;BytecodeSHA256=(Get-FileHash -Algorithm SHA256 -LiteralPath "$directory\apply-spatial.bin").Hash;Output=$run}
                Write-Host "$($case.Name) COMPILE=$compileExit SHADER=$shaderExit RUNTIME=$runExit"
                $run | Write-Host
            } finally {Pop-Location}
        }
    }
} finally {
    $after=@(Identity $workspaceRoot)
    [PSCustomObject]@{Results=$results;SourceChanged=(($before.Hash -join ',') -ne ($after.Hash -join ','));SourceAfter=$after;Scope='Unchanged original apply-spatial host/assertions; direct original compiler defines/includes; current vs accepted dirty baseline; no production edits'} | ConvertTo-Json -Depth 6 | Out-File "$output\execution.json" -Encoding utf8
}
$failed=@($results | Where-Object {$_.RuntimeExit -ne 0}).Count
Write-Output "SCATTERING_ORIGINAL_ASSERTION_FAILURES=$failed"
exit $failed
