param([string]$Evidence = 'CommunityShaders\build\ALL\mesh-20261114\geometry-runtime01\run01')
$ErrorActionPreference = 'Stop'
$dir = Split-Path -Parent $MyInvocation.MyCommand.Path
$root = (Resolve-Path (Join-Path $dir '..\..')).Path
if (-not [IO.Path]::IsPathRooted($Evidence)) { $Evidence = Join-Path $root $Evidence }
$Evidence = [IO.Path]::GetFullPath($Evidence)
$allowed = [IO.Path]::GetFullPath((Join-Path $root 'CommunityShaders\build\ALL\mesh-20261114\geometry-runtime01'))
if (-not $Evidence.StartsWith($allowed + '\', [StringComparison]::OrdinalIgnoreCase)) { throw 'Evidence must be a new run under geometry-runtime01' }
if (Test-Path -LiteralPath $Evidence) { throw "Evidence already exists; choose NEW run: $Evidence" }
New-Item -ItemType Directory $Evidence | Out-Null
$utf8 = New-Object Text.UTF8Encoding($false)
function Run-Native([string]$Program,[string[]]$Arguments,[string]$Stem) {
 $p = Start-Process -FilePath $Program -ArgumentList $Arguments -WorkingDirectory $Evidence -NoNewWindow -Wait -PassThru -RedirectStandardOutput "$Evidence\$Stem.stdout.txt" -RedirectStandardError "$Evidence\$Stem.stderr.txt"
 [IO.File]::WriteAllText("$Evidence\$Stem.exit.txt",[string]$p.ExitCode,$utf8)
 Write-Host "$Stem EXIT=$($p.ExitCode)"
 return $p.ExitCode
}
$vs = 'C:\Program Files\Microsoft Visual Studio\18\Community'
Import-Module (Join-Path $vs 'Common7\Tools\Microsoft.VisualStudio.DevShell.dll')
Enter-VsDevShell -VsInstallPath $vs -SkipAutomaticLocation -DevCmdArguments '-arch=x64 -host_arch=x64' | Out-Null
$snapshot = Join-Path $Evidence 'sources'
New-Item -ItemType Directory "$snapshot\Common", "$snapshot\GPUParticles" | Out-Null
$shaders = Join-Path $root 'CommunityShaders\features\GPUParticles\Shaders\GPUParticles'
Copy-Item "$shaders\MeshTriangle*.hlsl" $snapshot
Copy-Item "$shaders\MeshTriangle*.hlsli", "$shaders\GPUParticles.hlsli" "$snapshot\GPUParticles"
Copy-Item "$root\CommunityShaders\package\Shaders\Common\Random.hlsli" "$snapshot\Common"
foreach ($file in @('GPUParticlesMeshGeometry.h','GPUParticlesMeshGeometryRuntime.h','GPUParticlesRibbonBindings.h')) { Copy-Item "$root\CommunityShaders\src\Features\$file" $snapshot }
Copy-Item "$root\CommunityShaders\src\Buffer.h", "$root\CommunityShaders\src\Utils\D3D11ScopedBindings.h" $snapshot
Copy-Item "$dir\mesh_geometry_runtime_probe.cpp" $snapshot
Copy-Item $MyInvocation.MyCommand.Path $snapshot
Get-ChildItem $snapshot -Recurse -File | Get-FileHash -Algorithm SHA256 | Select-Object Path,Hash | Export-Csv "$Evidence\source_sha256.csv" -NoTypeInformation -Encoding UTF8
$cl = (Get-Command cl.exe).Source
$exit = Run-Native $cl @('/nologo','/EHsc','/std:c++20','/W4','/WX','/O2',('"'+$dir+'\mesh_geometry_runtime_probe.cpp"'),('/Fe:"'+$Evidence+'\mesh_geometry_runtime_probe.exe"'),'/link','d3d11.lib','d3dcompiler.lib','dxguid.lib','windowsapp.lib') 'host_compile'
if ($exit -ne 0) { throw 'Actual production runtime header host compile failed' }
$exit = Run-Native "$Evidence\mesh_geometry_runtime_probe.exe" @(('"'+$snapshot+'"'),('"'+$Evidence+'\raw"')) 'warp_run'
Get-ChildItem $Evidence -Recurse -File | Where-Object { $_.Name -ne 'artifact_sha256.csv' } | Get-FileHash -Algorithm SHA256 | Select-Object Path,Hash | Export-Csv "$Evidence\artifact_sha256.csv" -NoTypeInformation -Encoding UTF8
if ($exit -ne 0) { throw 'Production runtime WARP assertions failed' }
Write-Host 'MESH_GEOMETRY_RUNTIME_PROBE=PASS; no main-path/game integration claimed.'
