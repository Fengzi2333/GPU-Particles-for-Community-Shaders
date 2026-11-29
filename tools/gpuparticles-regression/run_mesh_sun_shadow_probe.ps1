param(
    [ValidatePattern('^[A-Za-z0-9][A-Za-z0-9_-]*$')]
    [string]$Run = (Get-Date -Format 'yyyyMMdd-HHmmss-fff')
)

$ErrorActionPreference = 'Stop'
$cs = (Resolve-Path (Join-Path $PSScriptRoot '..\..\CommunityShaders')).Path
$out = Join-Path $cs "build\ALL\mesh-sun-shadow\regression\$Run"
if (Test-Path -LiteralPath $out) { throw "Run already exists: $out" }
$vs = 'C:\Program Files\Microsoft Visual Studio\18\Community'
$utf8 = New-Object Text.UTF8Encoding($false)

# Stage only the production VS and its includes, using the normal Data\Shaders layout.
$shaderRoot = Join-Path $out 'Data\Shaders'
New-Item -ItemType Directory -Path "$shaderRoot\GPUParticles", "$shaderRoot\Common" | Out-Null
foreach ($file in @('MeshSunShadowVS.hlsl', 'GPUParticles.hlsli', 'MeshShadowGeometry.hlsli', 'MeshState.hlsli', 'MeshRenderGeometry.hlsli', 'CrossBillboard.hlsli')) {
    Copy-Item -LiteralPath "$cs\features\GPUParticles\Shaders\GPUParticles\$file" -Destination "$shaderRoot\GPUParticles\$file"
}
Copy-Item -LiteralPath "$cs\package\Shaders\Common\Random.hlsli" -Destination "$shaderRoot\Common\Random.hlsli"
Copy-Item -LiteralPath "$cs\package\Shaders\Common\FrameBuffer.hlsli" -Destination "$shaderRoot\Common\FrameBuffer.hlsli"

# Use the actual include resolver from Util::CompileShader with D3DCompileFromFile.
$d3d = [IO.File]::ReadAllText("$cs\src\Utils\D3D.cpp")
$start = $d3d.IndexOf('struct CustomInclude : public ID3DInclude', [StringComparison]::Ordinal)
if ($start -lt 0) { throw 'Missing production include resolver' }
$end = $d3d.IndexOf('ID3D11DeviceChild* CompileShader(', $start, [StringComparison]::Ordinal)
if ($end -lt 0) { throw 'Missing production include resolver end' }
[IO.File]::WriteAllText("$out\production_shader_include.inc", $d3d.Substring($start, $end - $start), $utf8)

$previousTemp, $previousTmp = $env:TEMP, $env:TMP
$env:TEMP = $env:TMP = $out
Push-Location $out
try {
    Import-Module "$vs\Common7\Tools\Microsoft.VisualStudio.DevShell.dll"
    Enter-VsDevShell -VsInstallPath $vs -SkipAutomaticLocation -DevCmdArguments '-arch=x64 -host_arch=x64' | Out-Null
    & cl.exe /nologo /EHsc /std:c++latest /W4 /WX /O2 /MT /I "$out" /I "$cs\src\Features" "$PSScriptRoot\mesh_sun_shadow_probe.cpp" /Fe:mesh-sun-shadow.exe /Fo:mesh-sun-shadow.obj /link d3d11.lib d3dcompiler.lib dxguid.lib | Tee-Object -Variable compileOutput
    $compileExit = $LASTEXITCODE
    [IO.File]::WriteAllLines("$out\compile.log", [string[]]$compileOutput, $utf8)
    if ($compileExit -ne 0) { throw "Mesh sun shadow host compile failed: $out\compile.log" }
    Write-Output 'MESH_SUN_SHADOW_HOST_COMPILE_EXIT=0'

    $archive = Join-Path $out 'mesh-sun-shadow-warp.zip'
    $extracted = Join-Path $out 'unpacked'
    Compress-Archive -LiteralPath "$out\mesh-sun-shadow.exe", "$out\Data" -DestinationPath $archive
    Expand-Archive -LiteralPath $archive -DestinationPath $extracted
    Push-Location $extracted
    try {
        & '.\mesh-sun-shadow.exe' | Tee-Object -Variable probeOutput
        $probeExit = $LASTEXITCODE
        [IO.File]::WriteAllLines("$out\execution.log", [string[]]$probeOutput, $utf8)
        if ($probeExit -ne 0) { throw "Mesh sun shadow WARP regression failed: $out\execution.log" }
    } finally { Pop-Location }
    Write-Output 'MESH_SUN_SHADOW_UNPACKED_EXIT=0'
    Write-Output "Offline WARP package: $archive (extract, then run mesh-sun-shadow.exe from the extracted root; requires D3D11 debug layer)"
} finally {
    Pop-Location
    $env:TEMP, $env:TMP = $previousTemp, $previousTmp
}
