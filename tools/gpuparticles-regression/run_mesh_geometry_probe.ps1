param([string]$Evidence = 'CommunityShaders\build\ALL\mesh-20261114\geometry01')
$ErrorActionPreference = 'Stop'
$dir = Split-Path -Parent $MyInvocation.MyCommand.Path
$root = (Resolve-Path (Join-Path $dir '..\..')).Path
if (-not [IO.Path]::IsPathRooted($Evidence)) { $Evidence = Join-Path $root $Evidence }
$Evidence = [IO.Path]::GetFullPath($Evidence)
$buildRoot = [IO.Path]::GetFullPath((Join-Path $root 'CommunityShaders\build\ALL'))
if (-not $Evidence.StartsWith($buildRoot + '\', [StringComparison]::OrdinalIgnoreCase)) { throw 'Evidence must be inside CommunityShaders/build/ALL' }
if (Test-Path -LiteralPath $Evidence) { throw "Evidence already exists; use a NEW run directory: $Evidence" }
# Without -Force: also reject a concurrent creator rather than overwriting a run.
New-Item -ItemType Directory $Evidence | Out-Null
$utf8 = New-Object Text.UTF8Encoding($false)
function Run-Native([string]$Program, [string[]]$Arguments, [string]$Stem) {
 $p = Start-Process -FilePath $Program -ArgumentList $Arguments -WorkingDirectory $Evidence -NoNewWindow -Wait -PassThru -RedirectStandardOutput "$Evidence\$Stem.stdout.txt" -RedirectStandardError "$Evidence\$Stem.stderr.txt"
 [IO.File]::WriteAllText("$Evidence\$Stem.exit.txt", [string]$p.ExitCode, $utf8)
 Write-Host "$Stem EXIT=$($p.ExitCode)"
 return $p.ExitCode
}
$vs = 'C:\Program Files\Microsoft Visual Studio\18\Community'
Import-Module (Join-Path $vs 'Common7\Tools\Microsoft.VisualStudio.DevShell.dll')
Enter-VsDevShell -VsInstallPath $vs -SkipAutomaticLocation -DevCmdArguments '-arch=x64 -host_arch=x64' | Out-Null
$cl = (Get-Command cl.exe).Source
$fxc = 'C:\Program Files (x86)\Windows Kits\10\bin\10.0.26100.0\x64\fxc.exe'
$production = Join-Path $root 'CommunityShaders\features\GPUParticles\Shaders\GPUParticles'
$common = Join-Path $root 'CommunityShaders\package\Shaders\Common\Random.hlsli'
$snapshot = Join-Path $Evidence 'sources'
New-Item -ItemType Directory -Force "$snapshot\Common" | Out-Null
Copy-Item "$production\MeshTriangle*.hlsl*" $snapshot -Force
Copy-Item "$production\GPUParticles.hlsli" $snapshot -Force
Copy-Item $common "$snapshot\Common" -Force
Copy-Item "$root\CommunityShaders\src\Features\GPUParticlesMeshGeometry.h" $snapshot -Force
Copy-Item "$dir\mesh_geometry_probe.cpp" $snapshot -Force
Copy-Item $MyInvocation.MyCommand.Path $snapshot -Force
Get-ChildItem $snapshot -Recurse -File | Get-FileHash -Algorithm SHA256 | Select-Object Path,Hash | Export-Csv "$Evidence\source_sha256.csv" -NoTypeInformation -Encoding UTF8
$exit = Run-Native $cl @('/nologo','/EHsc','/std:c++20','/W4','/WX','/O2',('"'+$dir+'\mesh_geometry_probe.cpp"'),('/Fe:"'+$Evidence+'\mesh_geometry_probe.exe"'),'/link','d3d11.lib') 'host_compile'
if ($exit -ne 0) { throw 'Host compilation failed' }
foreach ($variant in @('production','negative_billboard_count','negative_triangle_local')) {
 $path = Join-Path $Evidence $variant
 New-Item -ItemType Directory -Force $path | Out-Null
 Copy-Item "$snapshot\*.hlsl*" $path -Force
 Copy-Item "$snapshot\Common" $path -Recurse -Force
 if ($variant -ne 'production') {
  $file = if ($variant -eq 'negative_billboard_count') { "$path\MeshTriangleCountCS.hlsl" } else { "$path\MeshTriangleExpandCS.hlsl" }
  $text = [IO.File]::ReadAllText($file)
  $mutated = if ($variant -eq 'negative_billboard_count') { $text.Replace('if(d.x==0) count=2;', 'if(d.x==0) count=1;') } else { $text.Replace('uint2(entry,triangleIndex-Prefix[entry])','uint2(entry,triangleIndex-Prefix[entry]+1)') }
  if ($text -eq $mutated) { throw 'Mutation anchor missing' }
  [IO.File]::WriteAllText($file,$mutated,$utf8)
 }
 foreach ($stage in @('Count','Scan','Add','Expand','Args')) {
  $exit = Run-Native $fxc @('/nologo','/T','cs_5_0','/E','main','/Ges','/WX','/I',('"'+$path+'"'),'/Fo',('"'+$path+'\'+$stage+'.bin"'),('"'+$path+'\MeshTriangle'+$stage+'CS.hlsl"')) "$variant`_$stage`_compile"
  if ($exit -ne 0) { throw "$variant $stage compilation failed" }
 }
 $exit = Run-Native "$Evidence\mesh_geometry_probe.exe" @(('"'+$path+'"'),('"'+$path+'\raw"')) "$variant`_run"
 if ($variant -eq 'production' -and $exit -ne 0) { throw 'Production GPU assertions failed' }
 if ($variant -ne 'production' -and $exit -ne 2) { throw 'Compiled negative mutant not rejected by original assertions' }
}
Get-ChildItem $Evidence -Recurse -File | Where-Object { $_.Name -ne 'artifact_sha256.csv' } | Get-FileHash -Algorithm SHA256 | Select-Object Path,Hash | Export-Csv "$Evidence\artifact_sha256.csv" -NoTypeInformation -Encoding UTF8
Write-Host 'MESH_GEOMETRY_PROBE=PASS; production WARP assertion pass; two compiled mutants rejected. No main VS/material/raster/sort-chain equivalence claimed.'
