param(
    [ValidatePattern('^[a-zA-Z0-9][a-zA-Z0-9-]{0,95}$')]
    [string]$Label = ('nif-' + [DateTime]::UtcNow.ToString('yyyyMMdd-HHmmss-fff') + '-' + [Guid]::NewGuid().ToString('N').Substring(0, 8)),
    # Existing evidence parent directory, confined to this task's evidence tree.
    [string]$Evidence = ''
)
$ErrorActionPreference = 'Stop'
$directory = Split-Path -Parent $MyInvocation.MyCommand.Path
$root = (Resolve-Path (Join-Path $directory '..\..')).Path
$evidenceRoot = Join-Path $root 'CommunityShaders\build\ALL\mesh-20261114'
if ([string]::IsNullOrWhiteSpace($Evidence)) { $Evidence = $evidenceRoot }
if (-not [IO.Path]::IsPathRooted($Evidence)) { $Evidence = Join-Path $root $Evidence }
$evidenceParent = (Resolve-Path -LiteralPath $Evidence).Path
if (-not [IO.Directory]::Exists($evidenceParent) -or ($evidenceParent -ne $evidenceRoot -and -not $evidenceParent.StartsWith($evidenceRoot + '\', [StringComparison]::OrdinalIgnoreCase))) {
    throw 'Evidence must be an existing directory inside CommunityShaders/build/ALL/mesh-20261114'
}
# Do not let a custom evidence parent redirect outputs through a reparse point.
for ($ancestor = Get-Item -LiteralPath $evidenceParent; $ancestor -and $ancestor.FullName.Length -ge $root.Length; $ancestor = $ancestor.Parent) {
    if ($ancestor.Attributes -band [IO.FileAttributes]::ReparsePoint) { throw "Evidence ancestor is a reparse point: $($ancestor.FullName)" }
}
$build = Join-Path $evidenceParent $Label
if (Test-Path -LiteralPath $build) { throw "Evidence directory already exists; refusing overwrite: $build" }
New-Item -ItemType Directory -Path $build -ErrorAction Stop | Out-Null

# Start-Process avoids PowerShell 5.1 treating native stderr as terminating errors.
# Quote each argument using Windows CRT rules, including quotes and trailing backslashes.
function ConvertTo-NativeArgument([string]$Value) {
    '"' + [regex]::Replace([regex]::Replace($Value, '(\\*)"', '$1$1\"'), '(\\+)$', '$1$1') + '"'
}
function Invoke-Native([string]$Executable, [string[]]$NativeArguments, [string]$Stage, [string]$OutputName) {
    $commandLine = ($NativeArguments | ForEach-Object { ConvertTo-NativeArgument $_ }) -join ' '
    $options = @{ FilePath = $Executable; WorkingDirectory = $build; NoNewWindow = $true; Wait = $true; PassThru = $true; RedirectStandardOutput = (Join-Path $build $OutputName); RedirectStandardError = (Join-Path $build "$Stage.stderr.log") }
    if ($commandLine) { $options.ArgumentList = $commandLine }
    $process = Start-Process @options
    "$Stage=$($process.ExitCode)" | Out-File (Join-Path $build 'native-exits.log') -Append -Encoding utf8
    Write-Output "$Stage=$($process.ExitCode) (stdout: $OutputName; stderr: $Stage.stderr.log)"
    if ($process.ExitCode -ne 0) { throw "$Stage failed ($($process.ExitCode)); see $build" }
}
$visualStudio = 'C:\Program Files\Microsoft Visual Studio\18\Community'
Import-Module (Join-Path $visualStudio 'Common7\Tools\Microsoft.VisualStudio.DevShell.dll')
Enter-VsDevShell -VsInstallPath $visualStudio -SkipAutomaticLocation -DevCmdArguments '-arch=x64 -host_arch=x64' | Out-Null
$compiler = (Get-Command cl.exe -ErrorAction Stop).Source
Push-Location $build
try {
    Invoke-Native $compiler @('/nologo','/EHsc','/std:c++latest','/O2','/W4','/WX','/DNOMINMAX',"$directory\mesh_nif_probe.cpp","/Fe:$build\mesh_nif_probe.exe",'/link','d3d11.lib','dxguid.lib') 'compile' 'compile.log'
    Invoke-Native "$build\mesh_nif_probe.exe" @() 'probe' 'results.log'
    # Extract the existing project's actual include and preprocessor contracts. No CMake/build invocation.
    [xml]$project = [IO.File]::ReadAllText((Join-Path $root 'CommunityShaders\build\ALL\CommunityShaders.vcxproj'))
    $group = @($project.Project.ItemDefinitionGroup) | Where-Object { $_.Condition -like '*Release|x64*' } | Select-Object -First 1
    $includes = @($group.ClCompile.AdditionalIncludeDirectories -split ';' | Where-Object { $_ -and $_ -notlike '%(*' })
    $defines = @($group.ClCompile.PreprocessorDefinitions -split ';' | Where-Object { $_ -and $_ -notlike '%(*' -and $_ -notlike '*CMAKE_INTDIR*' })
    $arguments = @('/nologo','/EHsc','/std:c++latest','/Zs','/W3','/DNOMINMAX','/DNIF_RUNTIME_SYNTAX')
    $arguments += @($includes | ForEach-Object { '/I' + $_ })
    $arguments += @([regex]::Matches($group.ClCompile.AdditionalOptions, '/external:I "([^"]+)"') | ForEach-Object { '/external:I' + $_.Groups[1].Value })
    $arguments += @('/external:W0','/Zc:__cplusplus','/Zc:preprocessor','/utf-8')
    $arguments += @($defines | ForEach-Object { '/D' + $_ })
    $arguments += "$directory\mesh_nif_probe.cpp"
    Invoke-Native $compiler $arguments 'runtime-syntax' 'runtime-syntax.log'
    $sources = @('CommunityShaders\src\Features\GPUParticlesMeshNif.h','CommunityShaders\src\Features\GPUParticlesMeshNifD3D.h','CommunityShaders\src\Features\GPUParticlesMeshNifRuntime.h','CommunityShaders\src\Features\GPUParticlesMeshAsset.h','CommunityShaders\src\Features\GPUParticlesMeshPaths.h','tools\gpuparticles-regression\mesh_nif_probe.cpp','tools\gpuparticles-regression\run_mesh_nif_probe.ps1')
    $sources | ForEach-Object { $hash = Get-FileHash (Join-Path $root $_) -Algorithm SHA256; "$($hash.Hash)  $_" } | Out-File "$build\sourceSHA256.txt" -Encoding utf8
    'OFFLINE_ONLY=1','WARP_PROBE_EXIT=0','RUNTIME_SYNTAX_EXIT=0','REAL_D3D11_WARP=1','REAL_BSMODELDB_DEMAND=0','GAME_RUNTIME_VALIDATED=0' | Out-File "$build\scope.txt" -Encoding utf8
} finally { Pop-Location }
Write-Output "MESH_NIF_EVIDENCE=$build"
Write-Output 'MESH_NIF_PROBE_EXIT=0'
