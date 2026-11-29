param([ValidatePattern('^run-[a-zA-Z0-9-]+$')] [string]$RunName = ('run-' + [DateTime]::UtcNow.ToString('yyyyMMdd-HHmmss-fff')))

$ErrorActionPreference = 'Stop'
$repo = Split-Path -Parent $PSScriptRoot
$diagnostic = Join-Path $repo 'CommunityShaders\build\ALL\particle-collision-g0\diagnostic01'
$fixtures = Join-Path $diagnostic 'shader-proof-test'
$out = Join-Path $PSScriptRoot $RunName
New-Item -ItemType Directory -Path $out | Out-Null
$env:TEMP = $out
$env:TMP = $out
$env:VSCMD_SKIP_SENDTELEMETRY = '1'
foreach ($name in 'CL', '_CL_', 'LINK', '_LINK_') { [Environment]::SetEnvironmentVariable($name, $null, 'Process') }

$vs = 'C:\Program Files\Microsoft Visual Studio\18\Community'
$sdk = '10.0.26100.0'
Import-Module (Join-Path $vs 'Common7\Tools\Microsoft.VisualStudio.DevShell.dll')
Enter-VsDevShell -VsInstallPath $vs -SkipAutomaticLocation -DevCmdArguments "-arch=x64 -host_arch=x64 -winsdk=$sdk" | Out-Null
$cl = (Get-Command cl.exe -CommandType Application).Source
$fxc = Join-Path ${env:ProgramFiles(x86)} "Windows Kits\10\bin\$sdk\x64\fxc.exe"
if (-not $cl.StartsWith($vs, [StringComparison]::OrdinalIgnoreCase) -or $env:WindowsSDKVersion.TrimEnd('\') -ne $sdk) { throw 'Unexpected compiler or SDK' }
Write-Output "CL=$cl SDK=$sdk FXC=$fxc"

function Run-Logged([string]$Program, [string[]]$Flags, [string]$Log, [int]$ExpectedExit = 0) {
    $saved = $ErrorActionPreference
    try {
        $ErrorActionPreference = 'Continue'  # PS 5.1 native stderr.
        [string[]]$lines = @(& $Program @Flags 2>&1 | ForEach-Object { $_.ToString() })
        $code = $LASTEXITCODE
    } finally {
        $ErrorActionPreference = $saved
    }
    $report = @('COMMAND="' + $Program + '" "' + ($Flags -join '" "') + '"') + $lines + @("EXIT=$code")
    [IO.File]::WriteAllLines((Join-Path $out $Log), $report, [Text.UTF8Encoding]::new($false))
    $lines | Write-Host
    if ($code -ne $ExpectedExit) { throw "$Log exited $code (expected $ExpectedExit)" }
    return $lines
}

$source = Join-Path $PSScriptRoot 'cases.hlsl'
function Compile-VS($entry, $name = $entry, $profile = 'vs_5_0', [string[]]$defs = @()) {
    $null = Run-Logged $fxc (@('/nologo', '/T', $profile, '/E', $entry, '/Ges', '/WX', '/O3', '/Fo', "$out\$name.cso", '/Fc', "$out\$name.asm") + $defs + $source) "$name.fxc.log"
}

$proof = Join-Path $diagnostic 'CollisionShaderProof.h'
$metadata = Join-Path $repo 'CommunityShaders\src\Utils\D3D11ShaderMetadata.h'
$references = @($proof, (Join-Path $diagnostic 'CollisionPositionCone.h'), (Join-Path $diagnostic 'CollisionTerrainTrace.h'), $metadata,
    (Join-Path $fixtures 'utility-skinned.cso'), (Join-Path $fixtures 'lighting-skinned.cso'))
$before = Get-FileHash -LiteralPath $references -Algorithm SHA256
if ($before[0].Hash -ne 'A78D052F43A5BE5A52D522916DD90BB89CEAF3BAB77EFE0742DA4E9573943581') { throw 'Existing ShaderProof SHA256 does not match the frozen reference' }

foreach ($entry in 'Direct', 'Live', 'RelativeOnly', 'FixedB10', 'OriginOnly', 'OriginInAddress', 'ProjectionInAddress', 'DeadToPosition',
    'WrongW', 'InputW', 'WrongRow', 'WrongChannels', 'WrongQChannels', 'MixedQ', 'ClampClip', 'OffsetClip', 'ReprojectClip', 'ProjectionInQ',
    'OtherB12', 'OtherCameraSlot', 'OriginW', 'OtherRelative', 'DynamicB12', 'SideOutput', 'Branch') { Compile-VS $entry }
Compile-VS MatrixAtOrigin MatrixAtOrigin vs_5_0 @('/DORIGIN_MATRIX')
Compile-VS MatrixAtB10 MatrixAtB10 vs_5_0 @('/DBONE_MATRIX')
Compile-VS Direct WrongName vs_5_0 @('/DCAMERA_NAME=NotViewProj')
Compile-VS Direct WrongSlot vs_5_0 @('/DCAMERA_SLOT=b11')
Compile-VS Direct WrongOrientation vs_5_0 @('/DCAMERA_MAJOR=column_major')
Compile-VS Direct SM4 vs_4_0
Write-Output 'FXC_EXIT=0'
$undef = Run-Logged $fxc @('/nologo', '/T', 'vs_5_0', '/E', 'MaybeUndefined', '/Ges', '/WX', '/Od', '/Fo', "$out\MaybeUndefined.cso", $source) 'MaybeUndefined.fxc.log' 1
if (($undef -join "`n") -notmatch 'X4000: .* used without having been completely initialized') { throw 'FXC missing-initialization negative control did not reach X4000' }
Write-Output 'FXC_UNDEFINED_HLSL_EXPECTED_X4000=1'

$include = Join-Path $repo 'CommunityShaders\src'
$hostSource = Join-Path $PSScriptRoot 'ProjectionTailTests.cpp'
$exe = Join-Path $out 'ProjectionTailTests.exe'
$null = Run-Logged $cl @('/nologo', '/Bv', '/std:c++latest', '/EHsc', '/permissive-', '/W4', '/WX', '/Od', '/RTC1', '/MDd', '/Z7', '/utf-8',
    "/I$include", "/Fo$out\ProjectionTailTests.obj", "/Fe$exe", $hostSource, '/link', 'd3d11.lib', 'd3dcompiler.lib',
    '/DEBUG:FULL', '/INCREMENTAL:NO', "/PDB:$out\ProjectionTailTests.pdb") 'build.log'
Write-Output 'COMPILE_EXIT=0'
$null = Run-Logged $exe @($out, $fixtures) 'result.log'
Write-Output 'WARP_EXIT=0'
$after = Get-FileHash -LiteralPath $references -Algorithm SHA256
if (Compare-Object $before $after -Property Path, Hash) { throw 'A reference header or fixture changed during the run' }
Write-Output 'REFERENCES_UNCHANGED=1'
$hashes = Get-FileHash -LiteralPath (@((Join-Path $diagnostic 'CollisionProjectionTail.h'), $PSCommandPath, $source, $hostSource) + $references) -Algorithm SHA256
$manifest = @($hashes | ForEach-Object { 'SHA256={0} PATH={1}' -f $_.Hash.ToLowerInvariant(), $_.Path.Substring($repo.Length + 1) })
[IO.File]::WriteAllLines((Join-Path $out 'sha256.txt'), [string[]]$manifest, [Text.UTF8Encoding]::new($false))
$manifest | Write-Output
