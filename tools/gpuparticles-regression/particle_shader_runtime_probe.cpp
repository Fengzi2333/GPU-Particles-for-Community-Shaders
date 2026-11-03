// Offline compilation only: no D3D device, game, GPU dispatch or readback.
#include <Windows.h>
#include <d3dcompiler.h>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>
// The unchanged production handler contains legacy delete[] void*. MSVC warns
// C4150 under C++17; suppress only that warning around the extracted source.
#pragma warning(push)
#pragma warning(disable : 4150)
#include "custom_include_under_test.h"
#pragma warning(pop)

int main(int argc, char** argv)
{
    const bool baseline = argc > 1 && std::string(argv[1]) == "baseline";
    unsigned checks = 0, failures = 0;
    auto compile = [&](const char* file, const char* profile, std::vector<D3D_SHADER_MACRO> macros) {
        macros.push_back({"WINPC", ""});
        macros.push_back({"DX11", ""});
        macros.push_back({profile[0] == 'p' ? "PSHADER" : profile[0] == 'v' ? "VSHADER" : "COMPUTESHADER", ""});
        std::cout << "STAGE " << file << " " << profile << " DEFINES";
        for (const auto& macro : macros)
            std::cout << " " << macro.Name << "=" << (macro.Definition ? macro.Definition : "<null>");
        macros.push_back({nullptr, nullptr});
        CustomInclude include;
        ID3DBlob* blob = nullptr;
        ID3DBlob* errors = nullptr;
        const auto path = std::filesystem::path("Data/Shaders/GPUParticles") / file;
        const HRESULT result = D3DCompileFromFile(path.c_str(), macros.data(), &include,
            "main", profile, D3DCOMPILE_ENABLE_STRICTNESS | D3DCOMPILE_OPTIMIZATION_LEVEL3,
            0, &blob, &errors);
        const bool ok = SUCCEEDED(result) && blob && blob->GetBufferPointer() && blob->GetBufferSize() > 0;
        std::cout << " HRESULT=0x" << std::hex << static_cast<unsigned long>(result) << std::dec
                  << " BLOB_BYTES=" << (blob ? blob->GetBufferSize() : 0) << (ok ? " PASS\n" : " FAIL\n");
        if (errors) {
            std::cout.write(static_cast<const char*>(errors->GetBufferPointer()), static_cast<std::streamsize>(errors->GetBufferSize()));
            std::cout << '\n';
            errors->Release();
        }
        if (blob) blob->Release();
        ++checks;
        if (!ok) ++failures;
    };
    if (baseline) {
        compile("RenderPS.hlsl", "ps_5_0", {});
    } else {
        const char* lighting[] = {"IBL", "SSGI", "VOLUMETRIC_SHADOWS", "SKYLIGHTING"};
        for (unsigned mask = 0; mask < 16; ++mask) {
            for (unsigned variant = 0; variant < 4; ++variant) {
                std::vector<D3D_SHADER_MACRO> macros;
                for (unsigned bit = 0; bit < 4; ++bit)
                    if (mask & (1u << bit)) macros.push_back({lighting[bit], nullptr});
                if (variant & 1) macros.push_back({"GPUPARTICLES_PREMULTIPLIED", "1"});
                if (variant & 2) macros.push_back({"GPUPARTICLES_CLIP_PROBE", "1"});
                compile("RenderPS.hlsl", "ps_5_0", macros);
            }
        }
        compile("RenderVS.hlsl", "vs_5_0", {});
        compile("RenderVS.hlsl", "vs_5_0", {{"GPUPARTICLES_SORTED_LIST", "1"}});
        // Retained disabled culling shaders are checked but not enabled.
        compile("RenderVS.hlsl", "vs_5_0", {{"GPUPARTICLES_VISIBLE_LIST", "1"}});
        for (const char* file : {"SimulateCS.hlsl", "EmitCS.hlsl", "CullCS.hlsl", "SortBuildCS.hlsl", "SortHistogramCS.hlsl", "SortScanCS.hlsl", "SortScatterCS.hlsl", "PointLightingCS.hlsl"})
            compile(file, "cs_5_0", {});
        compile("PointLightingCS.hlsl", "cs_5_0", {{"INVERSE_SQUARE_LIGHTING", nullptr}});
        compile("ShadowAnchorProbe.hlsl", "vs_5_0", {});
        compile("ShadowAnchorProbe.hlsl", "ps_5_0", {});
    }
    // Missing-file negative control uses the real Open and never edits a shader.
    CustomInclude include;
    LPCVOID data = nullptr;
    UINT bytes = 0;
    const HRESULT missing = include.Open(D3D_INCLUDE_LOCAL,
        "GPUParticles/__runtime_probe_missing_82b86247.hlsli", nullptr, &data, &bytes);
    const bool negativeOk = FAILED(missing) && !data && bytes == 0;
    if (SUCCEEDED(missing) && data) include.Close(data);
    if (!negativeOk) ++failures;
    std::cout << "MISSING_INCLUDE_NEGATIVE_CONTROL=" << (negativeOk ? "PASS" : "FAIL") << '\n';
    std::cout << "RUNTIME_SHADER_CHECKS=" << checks << " FAILURES=" << failures << '\n';
    return failures ? 1 : 0;
}
