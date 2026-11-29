param([ValidatePattern('\A[A-Za-z0-9][A-Za-z0-9_-]{0,63}\z')][string]$Label = ('integration-' + [DateTime]::UtcNow.ToString('yyyyMMdd-HHmmss-fff')), [switch]$ScopeOnly, [switch]$Behavior)
$ErrorActionPreference = 'Stop'
$root = (Resolve-Path (Join-Path $PSScriptRoot '..\..')).Path
$evidenceRoot = Join-Path $root 'CommunityShaders\build\ALL\mesh-20261114\integration01'
$build = Join-Path $evidenceRoot $Label
if (Test-Path -LiteralPath $build) { throw "Refusing existing evidence run: $build" }
for ($ancestor = Get-Item -LiteralPath (Join-Path $root 'CommunityShaders\build\ALL'); $ancestor; $ancestor = $ancestor.Parent) {
    if ($ancestor.Attributes -band [IO.FileAttributes]::ReparsePoint) { throw 'Evidence ancestor is a reparse point' }
}
if ((Test-Path -LiteralPath $evidenceRoot) -and ((Get-Item -LiteralPath $evidenceRoot).Attributes -band [IO.FileAttributes]::ReparsePoint)) { throw 'Evidence parent is a reparse point' }
New-Item -ItemType Directory -Path $build -ErrorAction Stop | Out-Null
$utf8 = New-Object Text.UTF8Encoding($false)
$paths = @('CommunityShaders\src\Features\GPUParticles.cpp','CommunityShaders\src\Features\GPUParticles.h','CommunityShaders\src\Features\GPUParticlesPointLighting.h', 'tools\gpuparticles-regression\mesh_integration_probe.cpp','tools\gpuparticles-regression\mesh_integration_probe_syntax.cpp','tools\gpuparticles-regression\run_mesh_integration_probe.ps1','tools\gpuparticles-regression\mesh_render_probe.cpp')
$paths += @(Get-ChildItem -LiteralPath (Join-Path $root 'CommunityShaders\src\Features') -Filter 'GPUParticlesMesh*' -File | ForEach-Object { $_.FullName.Substring($root.Length+1) })
$paths += @(Get-ChildItem -LiteralPath (Join-Path $root 'CommunityShaders\features\GPUParticles\Shaders\GPUParticles') -File | ForEach-Object { $_.FullName.Substring($root.Length+1) })
function Snapshot([string]$Name) {
    $hashes = (($paths | Sort-Object -Unique | ForEach-Object { "$((Get-FileHash -Algorithm SHA256 -LiteralPath (Join-Path $root $_)).Hash)  $_" }) -join "`n") + "`n"
    [IO.File]::WriteAllText("$build\$Name.sha256.txt", $hashes, $utf8)
    return $hashes
}
$before = Snapshot 'sources-before'
function Invoke-Native([string]$Executable, [string[]]$NativeArguments, [string]$Stage) {
    $quoted = ($NativeArguments | ForEach-Object { '"' + [regex]::Replace([regex]::Replace($_, '(\\*)"', '$1$1\"'), '(\\+)$', '$1$1') + '"' }) -join ' '
    [IO.File]::WriteAllText("$build\$Stage.command.txt", ($Executable + "`n" + ($NativeArguments -join "`n") + "`n"), $utf8)
    $process = Start-Process -FilePath $Executable -ArgumentList $quoted -WorkingDirectory $build -NoNewWindow -Wait -PassThru -RedirectStandardOutput "$build\$Stage.stdout.log" -RedirectStandardError "$build\$Stage.stderr.log"
    [IO.File]::AppendAllText("$build\native-exits.log", "$Stage=$($process.ExitCode)`n", $utf8)
    Write-Output "$Stage=$($process.ExitCode)"
    if ($process.ExitCode -ne 0) { throw "$Stage failed; see $build" }
}
$vs = 'C:\Program Files\Microsoft Visual Studio\18\Community'
Import-Module (Join-Path $vs 'Common7\Tools\Microsoft.VisualStudio.DevShell.dll')
Enter-VsDevShell -VsInstallPath $vs -SkipAutomaticLocation -DevCmdArguments '-arch=x64 -host_arch=x64' | Out-Null
$compiler = (Get-Command cl.exe).Source
[xml]$project = [IO.File]::ReadAllText((Join-Path $root 'CommunityShaders\build\ALL\CommunityShaders.vcxproj'))
$group = @($project.Project.ItemDefinitionGroup) | Where-Object { $_.Condition -like '*Release|x64*' } | Select-Object -First 1
$includes = @($group.ClCompile.AdditionalIncludeDirectories -split ';' | Where-Object { $_ -and $_ -notlike '%(*' })
$defines = @($group.ClCompile.PreprocessorDefinitions -split ';' | Where-Object { $_ -and $_ -notlike '%(*' -and $_ -notlike '*CMAKE_INTDIR*' })
$arguments = @('/nologo','/EHsc','/std:c++latest','/Zs','/W3','/DNOMINMAX','/external:W0','/Zc:__cplusplus','/Zc:preprocessor','/utf-8')
$arguments += @($includes | ForEach-Object { '/I' + $_ })
$arguments += @([regex]::Matches($group.ClCompile.AdditionalOptions, '/external:I "([^"]+)"') | ForEach-Object { '/external:I' + $_.Groups[1].Value })
$arguments += @($defines | ForEach-Object { '/D' + $_ })
$arguments += @($group.ClCompile.DisableSpecificWarnings -split ';' | Where-Object { $_ -match '^\d+$' } | ForEach-Object { '/wd' + $_ })
$arguments += '/FI' + (Join-Path $root 'CommunityShaders\include\PCH.h')
if ($ScopeOnly) { $arguments += Join-Path $PSScriptRoot 'mesh_integration_probe_syntax.cpp' }
else { $arguments += Join-Path $root 'CommunityShaders\src\Features\GPUParticles.cpp' }
try {
    Invoke-Native $compiler $arguments 'production-syntax'
    if ($Behavior) {
        $fxc = 'C:\Program Files (x86)\Windows Kits\10\bin\10.0.26100.0\x64\fxc.exe'
        $sources = Join-Path $build 'sources'
        New-Item -ItemType Directory -Path $sources | Out-Null
        Copy-Item (Join-Path $root 'CommunityShaders\features\GPUParticles\Shaders\GPUParticles') "$sources\GPUParticles" -Recurse
        Copy-Item (Join-Path $root 'CommunityShaders\package\Shaders\Common') "$sources\Common" -Recurse
        Copy-Item (Join-Path $root 'CommunityShaders\build\ALL\aio\Shaders') "$sources\aio" -Recurse
        foreach ($feature in @('Dynamic Cubemaps','Exponential Height Fog','IBL','Skylighting','Light Limit Fix','Inverse Square Lighting','Volumetric Shadows')) {
            Copy-Item (Join-Path $root "CommunityShaders\features\$feature\Shaders\*") $sources -Recurse -Force
        }
        Invoke-Native $fxc @('/nologo','/T','vs_5_0','/E','main','/D','GPUPARTICLES_SORTED_LIST=1','/I',$sources,'/I',"$sources\aio",'/Fo',"$build\vs-sorted.bin","$sources\GPUParticles\MeshRenderVS.hlsl") 'vertex-compile'
        Invoke-Native $compiler @('/nologo','/std:c++latest','/EHsc','/O2','/W3','/DNOMINMAX','/DGPUPARTICLES_MESH_LOADER_OFFLINE',"$PSScriptRoot\mesh_integration_probe.cpp",(Join-Path $root 'CommunityShaders\src\Features\GPUParticlesMeshLoader.cpp'),"/Fe:$build\mesh_integration_probe.exe",'/link','d3d11.lib','d3dcompiler.lib') 'behavior-compile'
        Invoke-Native "$build\mesh_integration_probe.exe" @($build) 'behavior'
        Write-Output ([IO.File]::ReadAllText("$build\behavior.stdout.log"))
    }
} finally {
    $after = Snapshot 'sources-after'
    if ($before -cne $after) { throw 'Source drift during integration run; evidence not accepted' }
}
Write-Output "MESH_INTEGRATION_EVIDENCE=$build"
