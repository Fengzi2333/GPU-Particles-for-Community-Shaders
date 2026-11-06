#define NOMINMAX
#include <d3d11.h>
#include <d3dcompiler.h>
#include <wrl/client.h>
#include <array>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <limits>
#include <stdexcept>
#include <string>
#include <vector>
using Microsoft::WRL::ComPtr;
struct Vector { float x, y, z, w; };
struct CaseData { Vector origin{}, direction{}, lower{}, upper{}, coefficients{}, source{}; };
static_assert(sizeof(CaseData) == 96);
static void Require(HRESULT result) { if (FAILED(result)) throw std::runtime_error("D3D11 failure " + std::to_string(result)); }
int main(int argc, char** argv)
try {
    if (argc != 2) return 2;
    std::vector<CaseData> cases;
    std::vector<Vector> expected;
    auto box = [&](Vector origin, Vector direction, Vector lower, Vector upper, Vector result) {
        CaseData c{}; c.origin = origin; c.direction = direction; c.lower = lower; c.upper = upper;
        cases.push_back(c); expected.push_back(result);
    };
    box({0,0,-2,0}, {0,0,1,0}, {-1,-1,-1,0}, {1,1,1,0}, {1,1,3,0});
    box({0,0,0,0}, {0,0,1,0}, {-1,-1,-1,0}, {1,1,1,0}, {1,-1,1,0});
    box({2,0,-2,0}, {0,0,1,0}, {-1,-1,-1,0}, {1,1,1,0}, {});
    box({-1,0,-2,0}, {0,0,1,0}, {-1,-1,-1,0}, {1,1,1,0}, {1,1,3,0});
    box({0,0,2,0}, {0,0,-1,0}, {-1,-1,-1,0}, {1,1,1,0}, {1,1,3,0});
    box({0,0,-2,0}, {0,0,1,0}, {-1,-1,0,0}, {1,1,0.0001f,0}, {1,2,2.0001f,0});
    // A genuinely nonzero near-parallel direction must not be classified as parallel.
    box({-2,0,0,0}, {1e-9f,0,0,0}, {-1,-1,-1,0}, {1,1,1,0}, {1,1e9f,3e9f,0});
    box({0,0,-2,0}, {0,0,1,0}, {1,1,1,0}, {-1,-1,-1,0}, {});
    box({0,0,0,0}, {}, {-1,-1,-1,0}, {1,1,1,0}, {});
    for (float sigma : {0.f, 1e-8f, 0.001f, 0.69314718056f, 2.f, 50.f}) {
        for (float distance : {0.f, 1e-5f, 0.5f, 1.f, 3.f}) {
            for (unsigned steps : {1u, 2u, 64u}) {
                CaseData c{}; c.coefficients = {sigma, distance, float(steps), 1}; c.source = {0.3f,0.7f,1.1f,0};
                const double t = std::exp(-double(sigma) * distance);
                const double weight = sigma == 0 ? distance : -std::expm1(-double(sigma) * distance) / sigma;
                cases.push_back(c); expected.push_back({float(0.3 * weight),float(0.7 * weight),float(1.1 * weight),float(t)});
            }
        }
    }
    {
        CaseData c{}; c.coefficients = {0.001f, 3.f, 131072.f, 1}; c.source = {0.3f,0.7f,1.1f,0};
        double weight = -std::expm1(-0.003) / 0.001;
        cases.push_back(c); expected.push_back({float(0.3*weight),float(0.7*weight),float(1.1*weight),float(std::exp(-0.003))});
        const float nan = std::numeric_limits<float>::quiet_NaN();
        const float infinity = std::numeric_limits<float>::infinity();
        for (Vector invalid : {Vector{-1,1,1,1}, Vector{1,-1,1,1}, Vector{nan,1,1,1}, Vector{1,infinity,1,1}}) {
            c.coefficients = invalid; cases.push_back(c); expected.push_back({0,0,0,1});
            c.coefficients.w = 2; cases.push_back(c);
            const float initialWeight = 1.f - std::exp(-1.f);
            expected.push_back({0.2f*initialWeight,0.4f*initialWeight,0.6f*initialWeight,std::exp(-1.f)});
        }
        c.coefficients = {1,1,1,1};
        for (Vector invalidSource : {Vector{-1,0,0,0}, Vector{nan,0,0,0}, Vector{0,infinity,0,0}}) {
            c.source = invalidSource; cases.push_back(c); expected.push_back({0,0,0,1});
        }
    }
    ComPtr<ID3D11Device> device; ComPtr<ID3D11DeviceContext> context;
    D3D_FEATURE_LEVEL level{};
    Require(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &device, &level, &context));
    std::ifstream stream(argv[1], std::ios::binary);
    std::vector<char> code((std::istreambuf_iterator<char>(stream)), {});
    if (code.empty()) throw std::runtime_error("missing compute bytecode");
    ComPtr<ID3D11ComputeShader> shader; Require(device->CreateComputeShader(code.data(), code.size(), nullptr, &shader));
    D3D11_BUFFER_DESC desc{}; desc.ByteWidth = UINT(cases.size() * sizeof(CaseData)); desc.Usage = D3D11_USAGE_IMMUTABLE;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE; desc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED; desc.StructureByteStride = sizeof(CaseData);
    D3D11_SUBRESOURCE_DATA initial{}; initial.pSysMem = cases.data();
    ComPtr<ID3D11Buffer> input; Require(device->CreateBuffer(&desc, &initial, &input));
    ComPtr<ID3D11ShaderResourceView> view; Require(device->CreateShaderResourceView(input.Get(), nullptr, &view));
    desc.ByteWidth = UINT(cases.size() * sizeof(Vector)); desc.Usage = D3D11_USAGE_DEFAULT;
    desc.BindFlags = D3D11_BIND_UNORDERED_ACCESS; desc.StructureByteStride = sizeof(Vector);
    ComPtr<ID3D11Buffer> output; Require(device->CreateBuffer(&desc, nullptr, &output));
    ComPtr<ID3D11UnorderedAccessView> uav; Require(device->CreateUnorderedAccessView(output.Get(), nullptr, &uav));
    desc.Usage = D3D11_USAGE_STAGING; desc.BindFlags = 0; desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ; desc.MiscFlags = 0; desc.StructureByteStride = 0;
    ComPtr<ID3D11Buffer> staging; Require(device->CreateBuffer(&desc, nullptr, &staging));
    ID3D11ShaderResourceView* inputs[] = {view.Get()}; ID3D11UnorderedAccessView* outputs[] = {uav.Get()};
    context->CSSetShader(shader.Get(), nullptr, 0); context->CSSetShaderResources(0, 1, inputs); context->CSSetUnorderedAccessViews(0, 1, outputs, nullptr);
    context->Dispatch(UINT((cases.size() + 63) / 64), 1, 1);
    ID3D11UnorderedAccessView* empty[] = {nullptr}; context->CSSetUnorderedAccessViews(0, 1, empty, nullptr);
    context->CopyResource(staging.Get(), output.Get());
    D3D11_MAPPED_SUBRESOURCE mapped{}; Require(context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped));
    const auto* actual = static_cast<const Vector*>(mapped.pData);
    int failures = 0;
    for (size_t i = 0; i < cases.size(); ++i) {
        const float a[4] = {actual[i].x,actual[i].y,actual[i].z,actual[i].w};
        const float e[4] = {expected[i].x,expected[i].y,expected[i].z,expected[i].w};
        for (unsigned channel = 0; channel < 4; ++channel) {
            if (!std::isfinite(a[channel]) || std::abs(a[channel]-e[channel]) > 2e-6f + std::abs(e[channel]) * 2e-5f) {
                ++failures; std::printf("FAIL case=%zu channel=%u actual=%.9g expected=%.9g\n",i,channel,a[channel],e[channel]);
            }
        }
    }
    context->Unmap(staging.Get(), 0);
    std::printf("VOLUME_INTEGRATION_WARP checks=%zu failed=%d\n",cases.size()*4,failures);
    return failures ? 1 : 0;
} catch (const std::exception& error) { std::printf("ERROR %s\n",error.what()); return 2; }
