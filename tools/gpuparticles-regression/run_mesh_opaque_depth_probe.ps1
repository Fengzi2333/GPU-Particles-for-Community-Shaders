param(
    [ValidatePattern('\A[A-Za-z0-9][A-Za-z0-9_-]{0,63}\z')]
    [string]$Run = ([DateTime]::UtcNow.ToString('yyyyMMdd-HHmmss-fff'))
)
$ErrorActionPreference = 'Stop'
$root = (Resolve-Path (Join-Path $PSScriptRoot '..\..')).Path
$evidenceRoot = Join-Path $root 'CommunityShaders\build\ALL\mesh-opaque-fix'
$out = Join-Path $evidenceRoot ('depth-' + $Run)
$utf8 = New-Object Text.UTF8Encoding($false)
if (Test-Path -LiteralPath $out) { throw "Refusing existing evidence run: $out" }
for ($ancestor = [IO.DirectoryInfo]$evidenceRoot; $ancestor; $ancestor = $ancestor.Parent) {
    if (Test-Path -LiteralPath $ancestor.FullName) {
        $item = Get-Item -LiteralPath $ancestor.FullName
        if (!$item.PSIsContainer -or ($item.Attributes -band [IO.FileAttributes]::ReparsePoint)) {
            throw "Evidence ancestor is not an ordinary directory: $($ancestor.FullName)"
        }
    }
}
New-Item -ItemType Directory -Path $out -ErrorAction Stop | Out-Null
$sourceRoot = Join-Path $out 'sources'
New-Item -ItemType Directory -Path $sourceRoot | Out-Null
$sourcePaths = @(
    'CommunityShaders\src\Features\GPUParticlesMeshOpaqueDepth.h',
    'CommunityShaders\src\Utils\D3D.h',
    'CommunityShaders\src\Utils\D3D.cpp',
    'tools\gpuparticles-regression\mesh_opaque_depth_probe.cpp',
    'tools\gpuparticles-regression\run_mesh_opaque_depth_probe.ps1'
)
function Source-Snapshot([string]$Base) {
    return (($sourcePaths | ForEach-Object {
        "$((Get-FileHash -Algorithm SHA256 -LiteralPath (Join-Path $Base $_)).Hash)  $_"
    }) -join "`n") + "`n"
}
function Invoke-Native([string]$Executable, [string[]]$NativeArguments, [string]$Stage, [int]$ExpectedExit = 0) {
    $quoted = ($NativeArguments | ForEach-Object {
        '"' + [regex]::Replace([regex]::Replace($_, '(\\*)"', '$1$1\"'), '(\\+)$', '$1$1') + '"'
    }) -join ' '
    [IO.File]::WriteAllText((Join-Path $out "$Stage.command.txt"), $Executable + "`n" + ($NativeArguments -join "`n") + "`n", $utf8)
    $start = New-Object Diagnostics.ProcessStartInfo
    $start.FileName = $Executable
    $start.Arguments = $quoted
    $start.WorkingDirectory = $out
    $start.UseShellExecute = $false
    $start.CreateNoWindow = $true
    $start.RedirectStandardOutput = $true
    $start.RedirectStandardError = $true
    $start.StandardOutputEncoding = $utf8
    $start.StandardErrorEncoding = $utf8
    $process = New-Object Diagnostics.Process
    $process.StartInfo = $start
    try {
        if (!$process.Start()) { throw "$Stage failed to start" }
        $null = $process.Handle
        $stdout = $process.StandardOutput.ReadToEndAsync()
        $stderr = $process.StandardError.ReadToEndAsync()
        $process.WaitForExit()
        $exitCode = $process.ExitCode
        if ($null -eq $exitCode) { throw "$Stage returned no native exit code" }
        [IO.File]::WriteAllText((Join-Path $out "$Stage.stdout.log"), $stdout.GetAwaiter().GetResult(), $utf8)
        [IO.File]::WriteAllText((Join-Path $out "$Stage.stderr.log"), $stderr.GetAwaiter().GetResult(), $utf8)
        [IO.File]::AppendAllText((Join-Path $out 'native-exits.log'), "$Stage=$exitCode expected=$ExpectedExit`n", $utf8)
        Write-Host "$Stage=$exitCode expected=$ExpectedExit"
        if ($exitCode -ne $ExpectedExit) { throw "$Stage unexpected native exit $exitCode; see $out" }
    } finally { $process.Dispose() }
}
$environmentNames = @('TMP', 'TEMP', 'CL', '_CL_', 'LINK', '_LINK_', 'VSLANG', 'VSCMD_SKIP_SENDTELEMETRY')
$environmentBefore = @{}
foreach ($name in $environmentNames) { $environmentBefore[$name] = [Environment]::GetEnvironmentVariable($name, 'Process') }
$locationBefore = (Get-Location).Path
$before = $null
$sourceUnchanged = $false
$passed = $false
$negativeCaught = 0
$failure = $null
try {
    $env:TMP = $out
    $env:TEMP = $out
    $env:CL = $null
    $env:_CL_ = $null
    $env:LINK = $null
    $env:_LINK_ = $null
    $env:VSLANG = '1033'
    $env:VSCMD_SKIP_SENDTELEMETRY = '1'
    $before = Source-Snapshot $root
    [IO.File]::WriteAllText((Join-Path $out 'sources-before.sha256.txt'), $before, $utf8)
    foreach ($relative in $sourcePaths) {
        $destination = Join-Path $sourceRoot $relative
        New-Item -ItemType Directory -Path (Split-Path -Parent $destination) -Force | Out-Null
        Copy-Item -LiteralPath (Join-Path $root $relative) -Destination $destination -ErrorAction Stop
    }
    $copied = Source-Snapshot $sourceRoot
    [IO.File]::WriteAllText((Join-Path $out 'sources-compiled.sha256.txt'), $copied, $utf8)
    if ($before -cne $copied) { throw 'Source drift during snapshot: evidence rejected' }
    $vs = 'C:\Program Files\Microsoft Visual Studio\18\Community'
    Import-Module (Join-Path $vs 'Common7\Tools\Microsoft.VisualStudio.DevShell.dll')
    Enter-VsDevShell -VsInstallPath $vs -SkipAutomaticLocation -DevCmdArguments '-arch=x64 -host_arch=x64' | Out-Null
    if ((Get-Location).Path -cne $locationBefore) { throw 'VS DevShell unexpectedly changed working location' }
    $env:TMP = $out
    $env:TEMP = $out
    $compiler = (Get-Command cl.exe -ErrorAction Stop).Source
    $includeRoot = Join-Path $sourceRoot 'CommunityShaders\src\Features'
    $header = [IO.File]::ReadAllText((Join-Path $includeRoot 'GPUParticlesMeshOpaqueDepth.h'), $utf8)
    $probe = Join-Path $sourceRoot 'tools\gpuparticles-regression\mesh_opaque_depth_probe.cpp'
    foreach ($variant in @('positive', 'negative-no-write', 'negative-no-refresh')) {
        $variantOut = Join-Path $out $variant
        New-Item -ItemType Directory -Path $variantOut | Out-Null
        $include = $includeRoot
        if ($variant -ne 'positive') {
            $include = Join-Path $variantOut 'include'
            New-Item -ItemType Directory -Path $include | Out-Null
            if ($variant -eq 'negative-no-write') {
                $anchor = 'writeDescription.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ALL;'
                $replacement = 'writeDescription.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO;'
            } else {
                $anchor = 'context->CopyResource(cache.texture.get(), sourceTexture.get());'
                $replacement = 'if (replace) context->CopyResource(cache.texture.get(), sourceTexture.get());'
            }
            if ([regex]::Matches($header, [regex]::Escape($anchor)).Count -ne 1) { throw "Mutation anchor not unique: $variant" }
            [IO.File]::WriteAllText((Join-Path $include 'GPUParticlesMeshOpaqueDepth.h'), $header.Replace($anchor, $replacement), $utf8)
            [IO.File]::WriteAllText((Join-Path $variantOut 'fault.txt'), "$anchor`n=> $replacement`n", $utf8)
        }
        $executable = Join-Path $variantOut 'mesh_opaque_depth_probe.exe'
        $arguments = @(
            '/nologo', '/std:c++latest', '/EHsc', '/MD', '/O2', '/Zi', '/W4', '/WX', '/DNOMINMAX',
            '/utf-8', '/Zc:__cplusplus', '/Zc:preprocessor', ('/I' + $include),
            ('/Fo' + (Join-Path $variantOut 'probe.obj')), ('/Fd' + (Join-Path $variantOut 'compiler.pdb')),
            ('/Fe' + $executable), $probe, '/link', '/DEBUG:FULL', '/INCREMENTAL:NO',
            ('/PDB:' + (Join-Path $variantOut 'mesh_opaque_depth_probe.pdb')),
            'd3d11.lib', 'd3dcompiler.lib', 'dxgi.lib', 'dxguid.lib', 'windowsapp.lib'
        )
        Invoke-Native $compiler $arguments "$variant-compile-link"
        if ($variant -eq 'positive') {
            Invoke-Native $executable @($variantOut) "$variant-run"
            $summary = [IO.File]::ReadAllText((Join-Path $variantOut 'summary.json'), $utf8) | ConvertFrom-Json
            if (!$summary.pass -or !$summary.warpDebug -or $summary.debugWarningsErrors -ne 0 -or $summary.assertions -lt 200) {
                throw 'Positive run did not complete the real WARP/debug numerical contract'
            }
        } else {
            Invoke-Native $executable @($variantOut) "$variant-run" 2
            $text = [IO.File]::ReadAllText((Join-Path $out "$variant-run.stderr.log"), $utf8)
            $expected = if ($variant -eq 'negative-no-write') { 'mesh-self-occlusion-less' } else { 'scene-copy-refresh' }
            if ($text -notmatch ('(?m)^ASSERTION_FAILED=' + [regex]::Escape($expected) + ' CASE=')) {
                throw "$variant failed for the wrong reason; numerical oracle rejection required"
            }
            ++$negativeCaught
        }
    }
    $passed = $negativeCaught -eq 2
} catch {
    $failure = $_.Exception.ToString()
    [IO.File]::WriteAllText((Join-Path $out 'failure.log'), $failure + "`n", $utf8)
} finally {
    try {
        if ($null -ne $before) {
            $after = Source-Snapshot $root
            [IO.File]::WriteAllText((Join-Path $out 'sources-after.sha256.txt'), $after, $utf8)
            $sourceUnchanged = $before -ceq $after
            if (!$sourceUnchanged) { throw 'Source drift during run: evidence rejected' }
        } else { $passed = $false }
    } catch {
        $passed = $false
        $failure = $_.Exception.Message
        [IO.File]::AppendAllText((Join-Path $out 'failure.log'), $failure + "`n", $utf8)
    } finally {
        foreach ($name in $environmentNames) { [Environment]::SetEnvironmentVariable($name, $environmentBefore[$name], 'Process') }
    }
    $scope = @(
        "MESH_OPAQUE_DEPTH_SUITE_PASS=$([int]$passed)", "SOURCE_UNCHANGED=$([int]$sourceUnchanged)",
        "COMPILED_NUMERICAL_NEGATIVES_CAUGHT=$negativeCaught", 'DEVICE=D3D11 WARP with required debug layer',
        'PRODUCTION_HEADER_EXECUTED=1', 'PRODUCTION_CPU_READBACK_WAIT_FLUSH=0',
        'RENDER=single-pass color plus DepthWrite ALL; private DSV-only texture; readonly publication consumed with external ZERO-write state',
        'TEST_ONLY_BLOCKING_READBACK=1; used for numerical oracle and to complete retirement EVENT before Poll',
        'SUPPORTED=single mip base-level single-layer non-MSAA Texture2D; D16 D24S8 D32 D32S8 typed/typeless compatible families',
        'BUDGET=logical texture payload plus 4096 bytes per texture/view/query/state; includes active/candidate/retired; not a physical driver residency measurement',
        'NAMING=test fixture records canonical Util::SetResourceName calls and uses SDK SetPrivateData/SDK GUID; engine Utils/D3D.cpp not executed',
        'COMPILED_FAULTS=DepthWrite ALL changed to ZERO; per-frame CopyResource changed to first-allocation-only',
        'MAIN_MESH_INTEGRATION_EXECUTED=0', 'GAME_RUNTIME_VALIDATED=0', 'MO2_TOUCHED=0', 'DEPLOYED=0'
    ) -join "`n"
    [IO.File]::WriteAllText((Join-Path $out 'scope.txt'), $scope + "`n", $utf8)
    $artifacts = Get-ChildItem -LiteralPath $out -Recurse -File | Sort-Object FullName
    $hashes = (($artifacts | ForEach-Object {
        "$((Get-FileHash -Algorithm SHA256 -LiteralPath $_.FullName).Hash)  $($_.FullName.Substring($out.Length + 1))"
    }) -join "`n") + "`n"
    [IO.File]::WriteAllText((Join-Path $out 'artifacts.sha256.txt'), $hashes, $utf8)
}
if (!$passed) { throw "Mesh opaque depth probe failed: $failure; evidence: $out" }
Write-Host "MESH_OPAQUE_DEPTH_EVIDENCE=$out"
exit 0
