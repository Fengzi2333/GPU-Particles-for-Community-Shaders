param(
    [ValidatePattern('^[A-Za-z0-9][A-Za-z0-9_-]*$')]
    [string]$Run = (Get-Date -Format 'yyyyMMdd-HHmmss-fff')
)

$ErrorActionPreference = 'Stop'
$cs = (Resolve-Path (Join-Path $PSScriptRoot '..\..\CommunityShaders')).Path
$out = Join-Path $cs "build\ALL\mesh-sun-shadow\diag-regression\$Run"
if (Test-Path -LiteralPath $out) { throw "Run already exists: $out" }
$vs = 'C:\Program Files\Microsoft Visual Studio\18\Community'
$utf8 = New-Object Text.UTF8Encoding($false)

$shaderRoot = Join-Path $out 'Data\Shaders'
New-Item -ItemType Directory -Path "$shaderRoot\GPUParticles", "$shaderRoot\Common", "$out\Utils" | Out-Null
foreach ($file in @('MeshSunShadowVS.hlsl', 'MeshSunShadowProbeCS.hlsl', 'GPUParticles.hlsli', 'MeshShadowGeometry.hlsli', 'MeshState.hlsli', 'MeshRenderGeometry.hlsli', 'CrossBillboard.hlsli')) {
    Copy-Item -LiteralPath "$cs\features\GPUParticles\Shaders\GPUParticles\$file" -Destination "$shaderRoot\GPUParticles\$file"
}
foreach ($file in @('Random.hlsli', 'FrameBuffer.hlsli')) {
    Copy-Item -LiteralPath "$cs\package\Shaders\Common\$file" -Destination "$shaderRoot\Common\$file"
}

$d3d = [IO.File]::ReadAllText("$cs\src\Utils\D3D.cpp")
$start = $d3d.IndexOf('struct CustomInclude : public ID3DInclude', [StringComparison]::Ordinal)
if ($start -lt 0) { throw 'Missing production include resolver' }
$end = $d3d.IndexOf('ID3D11DeviceChild* CompileShader(', $start, [StringComparison]::Ordinal)
if ($end -lt 0) { throw 'Missing production include resolver end' }
$incSource = $d3d.Substring($start, $end - $start)
[IO.File]::WriteAllText("$out\production_shader_include.inc", $incSource, $utf8)

$shim = @'
#pragma once
#include <d3d11.h>
#include <d3dcompiler.h>
#include <wrl/client.h>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>
#include <utility>

namespace Util
{
#include "production_shader_include.inc"
    inline ID3D11Device*& TestDevice() noexcept { static ID3D11Device* d = nullptr; return d; }
    inline ID3DBlob* CompileShaderBlob(const wchar_t* path, std::vector<std::pair<const char*, const char*>> defines, const char* target)
    {
        CustomInclude include;
        std::vector<D3D_SHADER_MACRO> macros;
        for (const auto& [k, v] : defines) macros.push_back({ k, v });
        if (std::string(target).starts_with("cs_")) macros.push_back({ "COMPUTESHADER", "" });
        if (std::string(target).starts_with("vs_")) macros.push_back({ "VSHADER", "" });
        macros.push_back({ "WINPC", "" });
        macros.push_back({ "DX11", "" });
        macros.push_back({ nullptr, nullptr });
        ID3DBlob* blob = nullptr;
        ID3DBlob* err = nullptr;
        D3DCompileFromFile(path, macros.data(), &include, "main", target,
            D3DCOMPILE_ENABLE_STRICTNESS | D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &blob, &err);
        if (err) {
            std::fwrite(err->GetBufferPointer(), 1, err->GetBufferSize(), stdout);
            err->Release();
        }
        return blob;
    }
    inline ID3D11DeviceChild* CompileShader(const wchar_t* path, std::vector<std::pair<const char*, const char*>> defines, const char* target)
    {
        Microsoft::WRL::ComPtr<ID3DBlob> blob;
        blob.Attach(CompileShaderBlob(path, std::move(defines), target));
        if (!blob || !TestDevice()) return nullptr;
        if (std::string(target).starts_with("cs_")) {
            ID3D11ComputeShader* cs = nullptr;
            TestDevice()->CreateComputeShader(blob->GetBufferPointer(), blob->GetBufferSize(), nullptr, &cs);
            return cs;
        }
        return nullptr;
    }
    inline void SetResourceName(ID3D11DeviceChild*, const char*, ...) noexcept {}
}
'@
[IO.File]::WriteAllText("$out\Utils\D3D.h", $shim, $utf8)

$previousTemp, $previousTmp = $env:TEMP, $env:TMP
$env:TEMP = $env:TMP = $out
Push-Location $out
try {
    Import-Module "$vs\Common7\Tools\Microsoft.VisualStudio.DevShell.dll"
    Enter-VsDevShell -VsInstallPath $vs -SkipAutomaticLocation -DevCmdArguments '-arch=x64 -host_arch=x64' | Out-Null
    & cl.exe /nologo /EHsc /std:c++latest /W4 /WX /O2 /MT /I "$out" /I "$cs\src\Features" "$PSScriptRoot\mesh_sun_shadow_diagnostic_probe.cpp" /Fe:mesh-sun-shadow-diag.exe /Fo:mesh-sun-shadow-diag.obj /link d3d11.lib d3dcompiler.lib dxguid.lib | Tee-Object -Variable compileOutput
    $compileExit = $LASTEXITCODE
    [IO.File]::WriteAllLines("$out\compile.log", [string[]]$compileOutput, $utf8)
    if ($compileExit -ne 0) { throw "Mesh sun shadow diag host compile failed: $out\compile.log" }
    Write-Output 'MESH_SUN_SHADOW_DIAG_COMPILE_EXIT=0'

    $archive = Join-Path $out 'mesh-sun-shadow-diag-warp.zip'
    $extracted = Join-Path $out 'unpacked'
    Compress-Archive -LiteralPath "$out\mesh-sun-shadow-diag.exe", "$out\Data" -DestinationPath $archive
    Expand-Archive -LiteralPath $archive -DestinationPath $extracted
    Push-Location $extracted
    try {
        & '.\mesh-sun-shadow-diag.exe' | Tee-Object -Variable probeOutput
        $probeExit = $LASTEXITCODE
        [IO.File]::WriteAllLines("$out\execution.log", [string[]]$probeOutput, $utf8)
        if ($probeExit -ne 0) { throw "Mesh sun shadow diag WARP regression failed: $out\execution.log" }
    } finally { Pop-Location }
    Write-Output 'MESH_SUN_SHADOW_DIAG_UNPACKED_EXIT=0'
} finally {
    Pop-Location
    $env:TEMP, $env:TMP = $previousTemp, $previousTmp
}
