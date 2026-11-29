param([Parameter(Mandatory=$true)][ValidatePattern('^[A-Za-z0-9_-]+$')][string]$Run)
$ErrorActionPreference = 'Stop'
$root = (Resolve-Path (Join-Path $PSScriptRoot '..\..')).Path
$out = Join-Path $root "CommunityShaders\build\ALL\mesh-20261114\project-build01\$Run"
if (Test-Path -LiteralPath $out) { throw 'Refusing existing evidence directory' }
$utf8 = New-Object Text.UTF8Encoding($false)
$cache = Join-Path $root 'CommunityShaders\build\ALL\CMakeCache.txt'
if ([IO.File]::ReadAllText($cache) -notmatch '(?m)^AUTO_PLUGIN_DEPLOYMENT:BOOL=OFF\r?$') { throw 'Automatic deployment must be OFF' }
New-Item -ItemType Directory -Path $out | Out-Null
function Snapshot([string]$name) {
 $paths = @(Get-ChildItem -LiteralPath (Join-Path $root 'CommunityShaders\src'),(Join-Path $root 'CommunityShaders\include') -Recurse -File | Where-Object { $_.Extension -in @('.cpp','.h','.hpp','.hlsl','.hlsli') } | Select-Object -ExpandProperty FullName)
 $paths += @(Join-Path $root 'CommunityShaders\CMakeLists.txt'; Join-Path $root 'CommunityShaders\CMakePresets.json'; Join-Path $root 'tools\cs-build-task.bat')
 $text = (($paths | Sort-Object -Unique | ForEach-Object { "$((Get-FileHash -LiteralPath $_ -Algorithm SHA256).Hash)  $_" }) -join "`n")+"`n"
 [IO.File]::WriteAllText("$out\$name.sha256.txt",$text,$utf8)
 return $text
}
$before = Snapshot 'before'
$preserved = @()
# These are generated packaging outputs, never source. CMake POST_BUILD removes
# them; preserve every pre-existing tree by a same-volume rename first.
foreach ($relative in @('CommunityShaders\dist','CommunityShaders\build\ALL\zip')) {
 $path = Join-Path $root $relative
 if (Test-Path -LiteralPath $path) {
  $item = Get-Item -LiteralPath $path
  if (!$item.PSIsContainer -or ($item.Attributes -band [IO.FileAttributes]::ReparsePoint)) { throw "Unsafe packaging output: $path" }
  for ($ancestor = $item.Parent; $ancestor; $ancestor=$ancestor.Parent) { if ($ancestor.Attributes -band [IO.FileAttributes]::ReparsePoint) { throw 'Reparse output ancestor' } }
  $n=1; while (Test-Path -LiteralPath "$path.previous.$n") { $n++ }
  Move-Item -LiteralPath $path -Destination "$path.previous.$n"
  $preserved += [ordered]@{original=$path;preserved="$path.previous.$n"}
 }
}
[IO.File]::WriteAllText("$out\preserved.json",(ConvertTo-Json -InputObject @($preserved) -Depth 4),$utf8)
$exitCode=-1
try {
 $start=@{FilePath=(Join-Path $root 'tools\cs-build-task.bat');WorkingDirectory=$root;NoNewWindow=$true;PassThru=$true;RedirectStandardOutput="$out\build.stdout.log";RedirectStandardError="$out\build.stderr.log"}
 $process=Start-Process @start
 $null=$process.Handle
 $process.WaitForExit()
 $exitCode=$process.ExitCode
} finally {
 $after=Snapshot 'after'
 $result=[ordered]@{exitCode=$exitCode;sourceUnchanged=($before -ceq $after);preserved=@($preserved);scope='Actual CommunityShaders Release target; automatic deployment OFF; no shader gate or game claim'}
 [IO.File]::WriteAllText("$out\result.json",($result | ConvertTo-Json -Depth 5),$utf8)
 $result | ConvertTo-Json -Depth 5 | Write-Host
}
if ($exitCode -ne 0 -or $before -cne $after) { throw "Project build failed or source drifted; see $out" }
$log=[IO.File]::ReadAllText("$out\build.stdout.log")
if ($log -notmatch '(?m)^TASK_BUILD_EXIT=0\r?$') { throw 'Missing actual task-build success marker' }
Write-Host "MESH_PROJECT_BUILD_EXIT=0; EVIDENCE=$out"
