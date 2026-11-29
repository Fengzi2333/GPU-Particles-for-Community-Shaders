param(
    [Parameter(Mandatory=$true)][ValidateSet('Cross','RibbonProducer','RibbonConsumer','RibbonReload','RibbonBindings','CpuFour','PointExecution','RibbonSort')][string]$Suite,
    [Parameter(Mandatory=$true)][string]$OutputDirectory
)
$ErrorActionPreference='Stop'
. "$PSScriptRoot\legacy_regression_paths.ps1"
$workspace=[IO.Path]::GetFullPath((Join-Path $PSScriptRoot '..\..'))
$output=Assert-LegacyRegressionDirectory $OutputDirectory (Join-Path $workspace 'CommunityShaders\build\ALL\mesh-20261114\legacy-regression01')
if(Test-Path -LiteralPath $output){throw 'Specialist evidence already exists; choose a new run'}
if($env:GPUPARTICLES_LEGACY_OUTPUT_ROOT){throw 'Specialist entry requires a clean output environment'}
New-Item -ItemType Directory -Path $output | Out-Null
function Identity {
    $roots=@('CommunityShaders\src\Features','CommunityShaders\features\GPUParticles\Shaders','CommunityShaders\package\Shaders\Common','tools\gpuparticles-regression')
    foreach($root in $roots) {
        Get-ChildItem -LiteralPath (Join-Path $workspace $root) -Recurse -File | Where-Object {
            $_.Extension -in @('.cpp','.h','.hlsl','.hlsli','.py','.ps1') -and $_.FullName -notmatch '\\(build|logs|__pycache__)\\'
        } | ForEach-Object {Get-FileHash -Algorithm SHA256 -LiteralPath $_.FullName | Select-Object Path,Hash}
    }
}
$watch=[Diagnostics.Stopwatch]::StartNew()
$before=@(Identity)
$before | ConvertTo-Json -Depth 4 | Out-File "$output\source-before.json" -Encoding utf8
$results=@();$saved=@{}
foreach($name in @('TMP','TEMP','TMPDIR','PYTHONDONTWRITEBYTECODE')){$saved[$name]=[Environment]::GetEnvironmentVariable($name,'Process')}
$env:GPUPARTICLES_LEGACY_OUTPUT_ROOT=$output
New-Item -ItemType Directory -Path "$output\temp" | Out-Null
$env:TMP="$output\temp";$env:TEMP=$env:TMP;$env:TMPDIR=$env:TMP;$env:PYTHONDONTWRITEBYTECODE='1'
function Invoke-Recorded([string]$Name,[string]$Program,[string[]]$Arguments) {
    $ErrorActionPreference='Continue'
    $text=& $Program @Arguments 2>&1
    $code=$LASTEXITCODE
    $ErrorActionPreference='Stop'
    $text | ForEach-Object {$_.ToString()} | Out-File "$output\$Name.log" -Encoding utf8
    $text | ForEach-Object {Write-Host $_.ToString()}
    $record=[PSCustomObject]@{Name=$Name;Exit=$code;Program=$Program;Arguments=$Arguments}
    $record | ConvertTo-Json -Depth 4 | Out-File "$output\$Name.exit.json" -Encoding utf8
    $script:results+=$record
}
try {
    $vs='C:\Program Files\Microsoft Visual Studio\18\Community'
    Import-Module "$vs\Common7\Tools\Microsoft.VisualStudio.DevShell.dll"
    Enter-VsDevShell -VsInstallPath $vs -SkipAutomaticLocation -DevCmdArguments '-arch=x64 -host_arch=x64' | Out-Null
    switch($Suite) {
        'CpuFour' {
            foreach($name in @('particle_frame_lifecycle','emitter_reload','particle_shader_retry','volume_diagnostics')) {
                Invoke-Recorded $name 'powershell.exe' @('-NoProfile','-ExecutionPolicy','Bypass','-File',"$PSScriptRoot\run_${name}_probe.ps1")
            }
        }
        'RibbonSort' {Invoke-Recorded 'real-sort-reload' 'powershell.exe' @('-NoProfile','-ExecutionPolicy','Bypass','-File',"$PSScriptRoot\ribbon_full_reload.ps1")}
        'PointExecution' {Invoke-Recorded 'point-execution' 'powershell.exe' @('-NoProfile','-ExecutionPolicy','Bypass','-File',"$PSScriptRoot\run_particle_lighting_point_execution_probe.ps1")}
        'Cross' {
            Invoke-Recorded 'cross-cpu-shaders' 'python.exe' @('-B',"$PSScriptRoot\cross_validate.py")
            Invoke-Recorded 'cross-seven-cases' 'python.exe' @('-B',"$PSScriptRoot\cross_fix1_run.py",'--phase','green')
        }
        'RibbonProducer' {Invoke-Recorded 'producer' 'powershell.exe' @('-NoProfile','-ExecutionPolicy','Bypass','-File',"$PSScriptRoot\ribbon_producer_runtime.ps1")}
        'RibbonConsumer' {Invoke-Recorded 'consumer' 'powershell.exe' @('-NoProfile','-ExecutionPolicy','Bypass','-File',"$PSScriptRoot\ribbon_consumer_runtime.ps1")}
        'RibbonReload' {Invoke-Recorded 'reload' 'powershell.exe' @('-NoProfile','-ExecutionPolicy','Bypass','-File',"$PSScriptRoot\ribbon_reload_probe.ps1")}
        'RibbonBindings' {Invoke-Recorded 'bindings' 'powershell.exe' @('-NoProfile','-ExecutionPolicy','Bypass','-File',"$PSScriptRoot\ribbon_producer_bindings.ps1")}
    }
} finally {
    Remove-Item Env:GPUPARTICLES_LEGACY_OUTPUT_ROOT
    foreach($name in $saved.Keys){[Environment]::SetEnvironmentVariable($name,$saved[$name],'Process')}
    Get-ChildItem -LiteralPath $output -Recurse -File | Where-Object {$_.Extension -in @('.h','.inc','.cpp','.hlsl','.hlsli')} | ForEach-Object {
        Get-FileHash -Algorithm SHA256 -LiteralPath $_.FullName | Select-Object Path,Hash
    } | ConvertTo-Json -Depth 4 | Out-File "$output\extraction-sha256.json" -Encoding utf8
    $after=@(Identity)
    $after | ConvertTo-Json -Depth 4 | Out-File "$output\source-after.json" -Encoding utf8
    $changed=($before | ConvertTo-Json -Compress) -ne ($after | ConvertTo-Json -Compress)
    [PSCustomObject]@{Suite=$Suite;Results=$results;SourceChanged=$changed;RerunRequired=$changed;MeshProductionTested=$false;ProductionTraceTested=$false;ElapsedSeconds=$watch.Elapsed.TotalSeconds} | ConvertTo-Json -Depth 5 | Out-File "$output\execution.json" -Encoding utf8
}
$failed=@($results | Where-Object {$_.Exit -ne 0}).Count
if($changed){$failed++;Write-Output 'SOURCE_CHANGED=1 RERUN_REQUIRED=1'}
Write-Output "SPECIALIST_FAILED=$failed SUITE=$Suite"
exit $failed
