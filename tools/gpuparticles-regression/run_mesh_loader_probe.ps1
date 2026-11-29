param([ValidatePattern('\A[A-Za-z0-9][A-Za-z0-9_-]{0,63}\z')][string]$Label = ('loader-' + [DateTime]::UtcNow.ToString('yyyyMMdd-HHmmss-fff')))
$ErrorActionPreference = 'Stop'
$directory = Split-Path -Parent $MyInvocation.MyCommand.Path
$root = (Resolve-Path (Join-Path $directory '..\..')).Path
$evidenceRoot = Join-Path $root 'CommunityShaders\build\ALL\mesh-20261114\loader01'
$build = Join-Path $evidenceRoot $Label
if (Test-Path -LiteralPath $build) { throw "Refusing existing evidence run: $build" }
for ($ancestor = Get-Item -LiteralPath (Join-Path $root 'CommunityShaders\build\ALL'); $ancestor; $ancestor = $ancestor.Parent) {
    if ($ancestor.Attributes -band [IO.FileAttributes]::ReparsePoint) { throw 'Evidence ancestor is a reparse point' }
}
if ((Test-Path -LiteralPath $evidenceRoot) -and ((Get-Item -LiteralPath $evidenceRoot).Attributes -band [IO.FileAttributes]::ReparsePoint)) { throw 'Evidence parent reparse point' }
New-Item -ItemType Directory -Path $build -ErrorAction Stop | Out-Null
$utf8 = New-Object Text.UTF8Encoding($false)
function Invoke-Native([string]$Executable, [string[]]$NativeArguments, [string]$Stage) {
    $arguments = ($NativeArguments | ForEach-Object { '"' + [regex]::Replace([regex]::Replace($_, '(\\*)"', '$1$1\"'), '(\\+)$', '$1$1') + '"' }) -join ' '
    [IO.File]::WriteAllText("$build\$Stage.command.txt", ($Executable + "`n" + ($NativeArguments -join "`n") + "`n"), $utf8)
    $options = @{ FilePath = $Executable; WorkingDirectory = $build; NoNewWindow = $true; Wait = $true; PassThru = $true; RedirectStandardOutput = "$build\$Stage.stdout.log"; RedirectStandardError = "$build\$Stage.stderr.log" }
    if ($arguments) { $options.ArgumentList = $arguments }
    $process = Start-Process @options
    [IO.File]::AppendAllText("$build\native-exits.log", "$Stage=$($process.ExitCode)`n", $utf8)
    Write-Output "$Stage=$($process.ExitCode)"
    if ($process.ExitCode -ne 0) { throw "$Stage failed; see $build" }
}
$sourcePaths = @('CommunityShaders\src\Features\GPUParticlesMeshLoader.h','CommunityShaders\src\Features\GPUParticlesMeshLoader.cpp','CommunityShaders\src\Features\GPUParticlesMeshNifMaterials.h','CommunityShaders\src\Features\GPUParticlesMeshFiles.h','CommunityShaders\src\Features\GPUParticlesMeshNifRuntime.h','CommunityShaders\src\Features\GPUParticlesMeshNif.h','CommunityShaders\src\Features\GPUParticlesMeshNifD3D.h','CommunityShaders\src\Features\GPUParticlesMeshAsset.h','CommunityShaders\src\Features\GPUParticlesMeshObj.h','CommunityShaders\src\Features\GPUParticlesMeshPaths.h','CommunityShaders\src\Features\GPUParticlesMeshConfig.h','tools\gpuparticles-regression\mesh_loader_probe.cpp','tools\gpuparticles-regression\mesh_asset_probe.cpp','tools\gpuparticles-regression\mesh_config_probe.cpp','CommunityShaders\src\Features\GPUParticlesMeshGpu.h','tools\gpuparticles-regression\run_mesh_loader_probe.ps1')
function Snapshot([string]$Name) {
    $snapshot = (($sourcePaths | ForEach-Object { $hash = Get-FileHash -Algorithm SHA256 -LiteralPath (Join-Path $root $_); "$($hash.Hash)  $_" }) -join "`n") + "`n"
    [IO.File]::WriteAllText("$build\$Name.sha256.txt", $snapshot, $utf8)
    return $snapshot
}
$before = Snapshot 'sources-before'
$vs = 'C:\Program Files\Microsoft Visual Studio\18\Community'
Import-Module (Join-Path $vs 'Common7\Tools\Microsoft.VisualStudio.DevShell.dll')
Enter-VsDevShell -VsInstallPath $vs -SkipAutomaticLocation -DevCmdArguments '-arch=x64 -host_arch=x64' | Out-Null
$compiler = (Get-Command cl.exe).Source
$loader = Join-Path $root 'CommunityShaders\src\Features\GPUParticlesMeshLoader.cpp'
Push-Location $build
try {
    Invoke-Native $compiler @('/nologo','/EHsc','/std:c++latest','/O2','/W4','/WX','/DNOMINMAX','/DGPUPARTICLES_MESH_LOADER_OFFLINE',"$directory\mesh_loader_probe.cpp",$loader,"/Fe:$build\mesh_loader_probe.exe") 'compile'
    Invoke-Native "$build\mesh_loader_probe.exe" @($build) 'probe'
    Invoke-Native $compiler @('/nologo','/EHsc','/std:c++latest','/permissive-','/O2','/W4','/WX',"$directory\mesh_asset_probe.cpp","/Fe:$build\mesh_asset_probe.exe") 'asset-compile'
    Invoke-Native "$build\mesh_asset_probe.exe" @() 'asset-probe'
    Invoke-Native $compiler @('/nologo','/EHsc','/std:c++latest','/permissive-','/O2','/W4','/WX',('/I' + (Join-Path $root 'CommunityShaders\src\Features')),"$directory\mesh_config_probe.cpp","/Fe:$build\mesh_config_probe.exe") 'config-compile'
    Invoke-Native "$build\mesh_config_probe.exe" @() 'config-probe'
    [xml]$project = [IO.File]::ReadAllText((Join-Path $root 'CommunityShaders\build\ALL\CommunityShaders.vcxproj'))
    $group = @($project.Project.ItemDefinitionGroup) | Where-Object { $_.Condition -like '*Release|x64*' } | Select-Object -First 1
    $includes = @($group.ClCompile.AdditionalIncludeDirectories -split ';' | Where-Object { $_ -and $_ -notlike '%(*' })
    $defines = @($group.ClCompile.PreprocessorDefinitions -split ';' | Where-Object { $_ -and $_ -notlike '%(*' -and $_ -notlike '*CMAKE_INTDIR*' })
    $arguments = @('/nologo','/EHsc','/std:c++latest','/Zs','/W3','/DNOMINMAX','/external:W0','/Zc:__cplusplus','/Zc:preprocessor','/utf-8')
    $arguments += @($includes | ForEach-Object { '/I' + $_ })
    $arguments += @([regex]::Matches($group.ClCompile.AdditionalOptions, '/external:I "([^"]+)"') | ForEach-Object { '/external:I' + $_.Groups[1].Value })
    $arguments += @($defines | ForEach-Object { '/D' + $_ })
    $arguments += @($group.ClCompile.DisableSpecificWarnings -split ';' | Where-Object { $_ -match '^\d+$' } | ForEach-Object { '/wd' + $_ })
    $arguments += $loader
    Invoke-Native $compiler $arguments 'production-syntax'
    $after = Snapshot 'sources-after'
    if ($before -cne $after) { throw 'Source drift during probe' }
    [IO.File]::WriteAllText("$build\scope.txt", "SOURCE_UNCHANGED=1`nPRODUCTION_LOADER_OBJ=1`nPRODUCTION_COMMONLIB_SYNTAX=1`nREAL_BSMODELDB_DEMAND=0`nSKSE_TASK_EXECUTED=0`nGAME_RUNTIME_VALIDATED=0`n", $utf8)
} finally { Pop-Location }
Write-Output "MESH_LOADER_EVIDENCE=$build"
exit 0
