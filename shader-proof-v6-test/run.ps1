param(
    [ValidatePattern('^run-[a-zA-Z0-9-]+$')]
    [string] $RunName = ('run-' + [DateTime]::UtcNow.ToString('yyyyMMdd-HHmmss-fff'))
)

$ErrorActionPreference = 'Stop'
$repo = Split-Path -Parent $PSScriptRoot
$diagnostic = Join-Path $repo 'CommunityShaders\build\ALL\particle-collision-g0\diagnostic01'
$fixtures = Join-Path $diagnostic 'shader-proof-test'
$before = Join-Path $PSScriptRoot 'CollisionShaderProof.baseline.h'
$after = Join-Path $diagnostic 'CollisionShaderProof.h'
$expectedBaseline = '22C1412E5BBF8002C9E903681F293455460EF8B377FE69175D86B6A6F7454F2B'
if ((Get-FileHash -LiteralPath $before -Algorithm SHA256).Hash -ne $expectedBaseline) {
    throw 'Wrong ShaderProof baseline header'
}
$out = Join-Path $PSScriptRoot $RunName
if (Test-Path -LiteralPath $out) { throw "Refusing to overwrite $out" }
New-Item -Path $out -ItemType Directory | Out-Null
Set-Location -LiteralPath $out
$env:TEMP = $out
$env:TMP = $out
$env:VSCMD_SKIP_SENDTELEMETRY = '1'
$env:CL = $null
$env:_CL_ = $null
$env:LINK = $null
$env:_LINK_ = $null

$vs = 'C:\Program Files\Microsoft Visual Studio\18\Community'
Import-Module (Join-Path $vs 'Common7\Tools\Microsoft.VisualStudio.DevShell.dll')
Enter-VsDevShell -VsInstallPath $vs -SkipAutomaticLocation -DevCmdArguments '-arch=x64 -host_arch=x64 -winsdk=10.0.26100.0' | Out-Null
$cl = (Get-Command cl.exe -CommandType Application).Source
if (-not $cl.StartsWith($vs, [StringComparison]::OrdinalIgnoreCase) -or $env:WindowsSDKVersion.TrimEnd('\') -ne '10.0.26100.0') {
    throw "Expected VS18 and SDK 10.0.26100.0; got $cl and $env:WindowsSDKVersion"
}

function Invoke-Logged([string] $program, [string[]] $flags, [string] $log, [string[]] $prefix = @()) {
    $saved = $ErrorActionPreference
    try {
        $ErrorActionPreference = 'Continue'  # PowerShell 5.1 wraps native stderr in ErrorRecord.
        [string[]] $lines = @(& $program @flags 2>&1 | ForEach-Object { $_.ToString() })
        $code = $LASTEXITCODE
    } finally {
        $ErrorActionPreference = $saved
    }
    $footer = "EXIT=$code"
    [IO.File]::WriteAllLines((Join-Path $out $log), $prefix + @("COMMAND=$program $($flags -join ' ')") + $lines + @($footer), [Text.UTF8Encoding]::new($false))
    foreach ($line in $prefix + $lines + @($footer)) { Write-Host $line }
    if ($code -ne 0) { exit $code }
}

$test = Join-Path $PSScriptRoot 'ShaderProofTests.cpp'
$inputs = @($before, $after, $test, $PSCommandPath) | ForEach-Object {
    $hash = Get-FileHash -LiteralPath $_ -Algorithm SHA256
    "SHA256=$(($hash.Hash).ToLowerInvariant()) PATH=$($hash.Path)"
}
$include = Join-Path $repo 'CommunityShaders\src'
Invoke-Logged $cl @('/nologo', '/Bv', '/std:c++latest', '/EHsc', '/permissive-', '/W4', '/WX', '/O2', '/MT', '/utf-8',
    "/I$include", '/FoShaderProofTests.obj', '/FeShaderProofTests.exe', $test, '/link', 'd3d11.lib', 'd3dcompiler.lib') 'build.log' (@("SDK=$env:WindowsSDKVersion") + $inputs)
Invoke-Logged '.\ShaderProofTests.exe' @($fixtures) 'result.log'
