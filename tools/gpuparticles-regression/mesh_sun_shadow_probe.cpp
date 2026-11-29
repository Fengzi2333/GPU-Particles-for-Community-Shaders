// Standalone D3D11 WARP host: exercise the production native Mesh sun depth draw.
#define NOMINMAX
#include <d3d11sdklayers.h>
#include <d3dcompiler.h>
#include <d3d11shader.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <format>
#include <fstream>
#include <iostream>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <tuple>
#include <vector>

#include "GPUParticlesMeshAsset.h"
#include "GPUParticlesMeshGpu.h"
#include "GPUParticlesShadowRoute.h"
#include "GPUParticlesSunShadowDraw.h"

namespace
{
    #include "production_shader_include.inc"

    namespace Sun = GPUParticlesSunShadow;
    namespace Mesh = GPUParticlesMesh;
    using GPUParticlesShadows::Classify;
    using GPUParticlesShadows::Route;
    using namespace DirectX;
    using Microsoft::WRL::ComPtr;

    constexpr UINT Extent = 32, Mips = 2, Slices = 3, Mip = 1, Slice = 2;
    constexpr UINT Frame = 71, Emitter = 1, MainSlot = 2, AuxSlot = 1, Quota = 1;
    constexpr uint64_t MeshGeneration = 0xbeefcafe12345678ull;
    constexpr UINT MainToken = 0x7631, Stencil = 0x69;
    constexpr XMFLOAT3 Absolute{ 16777216.f, -8388608.f, 1024.f };
    constexpr D3D11_VIEWPORT Port{ 5, 3, 22, 26, .125f, .875f };
    constexpr D3D11_RECT Whole{ 5, 3, 27, 29 }, NearRect{ 11, 10, 13, 12 }, FarRect{ 20, 16, 24, 20 };
    constexpr std::array<UINT, 3> ConstantSlots{ 0, 1, 4 };
    constexpr std::array<UINT, 6> ViewSlots{ 0, 11, 12, 13, 14, 15 };
    constexpr float Tolerance = 5e-6f;
    constexpr XMFLOAT3 CameraOrigin{ Absolute.x - 10.f, Absolute.y + 20.f, Absolute.z - 5.f };

    struct alignas(16) NativePerFrame
    {
        XMFLOAT4X4 cameraView;
        XMFLOAT4X4 cameraProj;
        XMFLOAT4X4 cameraViewProj;
        XMFLOAT4X4 cameraViewProjUnjittered;
        XMFLOAT4X4 cameraPrevViewProjUnjittered;
        XMFLOAT4X4 cameraProjUnjittered;
        XMFLOAT4X4 cameraProjUnjitteredInverse;
        XMFLOAT4X4 cameraViewInverse;
        XMFLOAT4X4 cameraViewProjInverse;
        XMFLOAT4X4 cameraProjInverse;
        XMFLOAT4 cameraPosAdjust;
        XMFLOAT4 cameraPrevPosAdjust;
        XMFLOAT4 frameParams;
        XMFLOAT4 dr1;
        XMFLOAT4 dr2;
    };
    static_assert(sizeof(NativePerFrame) == 720);

    void Require(bool condition, std::string_view message)
    {
        if (!condition) throw std::runtime_error(std::string(message));
    }

    void Check(HRESULT result, std::string_view operation)
    {
        if (FAILED(result)) throw std::runtime_error(std::format("{}: HRESULT {:#010x}", operation, static_cast<uint32_t>(result)));
    }

    struct Particle
    {
        XMFLOAT3 position; float life;
        XMFLOAT3 velocity; float maxLife;
        float size; XMFLOAT3 color;
        uint32_t emitterIndex; XMFLOAT3 padding;
    };
    static_assert(sizeof(Particle) == 64 && offsetof(Particle, emitterIndex) == 48);
    static_assert(Slice != 0 && Mip != 0);

    ComPtr<ID3DBlob> CompileFixture(const char* code, const char* profile)
    {
        ComPtr<ID3DBlob> shader, errors;
        const auto result = D3DCompile(code, std::strlen(code), "mesh_sun_shadow_probe", nullptr, nullptr,
            "main", profile, D3DCOMPILE_ENABLE_STRICTNESS | D3DCOMPILE_WARNINGS_ARE_ERRORS, 0, &shader, &errors);
        if (errors) std::cout << static_cast<const char*>(errors->GetBufferPointer());
        Check(result, "compile fixture shader");
        return shader;
    }

    ComPtr<ID3DBlob> CompileProduction()
    {
        CustomInclude include;
        ComPtr<ID3DBlob> shader, errors;
        constexpr D3D_SHADER_MACRO defines[]{ { "VSHADER", "" }, { "WINPC", "" }, { "DX11", "" }, { nullptr, nullptr } };
        const auto result = D3DCompileFromFile(L"Data\\Shaders\\GPUParticles\\MeshSunShadowVS.hlsl", defines, &include,
            "main", "vs_5_0", D3DCOMPILE_ENABLE_STRICTNESS | D3DCOMPILE_OPTIMIZATION_LEVEL3 | D3DCOMPILE_WARNINGS_ARE_ERRORS,
            0, &shader, &errors);
        if (errors) std::cout << static_cast<const char*>(errors->GetBufferPointer());
        Check(result, "compile production MeshSunShadowVS.hlsl");
        ComPtr<ID3D11ShaderReflection> reflection;
        Check(D3DReflect(shader->GetBufferPointer(), shader->GetBufferSize(), IID_PPV_ARGS(&reflection)), "reflect MeshSunShadowVS");
        for (const auto& [name, bytes, slot] : { std::tuple{ "EmitterCB", 304u, 0u }, { "MeshSunProjectionCB", 96u, 1u },
                 { "MeshSunDrawCB", 32u, 4u } }) {
            D3D11_SHADER_BUFFER_DESC layout{};
            Check(reflection->GetConstantBufferByName(name)->GetDesc(&layout), name);
            D3D11_SHADER_INPUT_BIND_DESC binding{};
            Check(reflection->GetResourceBindingDescByName(name, &binding), name);
            Require(layout.Size == bytes && binding.BindPoint == slot && binding.Type == D3D_SIT_CBUFFER, name);
        }
        constexpr const char* names[]{ "MeshShadowParticles", "MeshShadowVertices", "MeshShadowTriangles",
            "MeshShadowEmitters", "MeshShadowStates", "MeshShadowDraws" };
        for (size_t i = 0; i < ViewSlots.size(); ++i) {
            D3D11_SHADER_INPUT_BIND_DESC binding{};
            Check(reflection->GetResourceBindingDescByName(names[i], &binding), names[i]);
            Require(binding.BindPoint == ViewSlots[i] && binding.Type == D3D_SIT_STRUCTURED, names[i]);
        }
        std::cout << "PRODUCTION_VS=vs_5_0 b0:304 b1:96 b4:32 t0,t11..15\n";
        return shader;
    }

    struct Gpu
    {
        ComPtr<ID3D11Device> device;
        ComPtr<ID3D11DeviceContext> context;
        ComPtr<ID3D11DeviceContext1> context1;
        ComPtr<ID3D11InfoQueue> messages;

        Gpu()
        {
            constexpr D3D_FEATURE_LEVEL levels[]{ D3D_FEATURE_LEVEL_11_0 };
            Check(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, D3D11_CREATE_DEVICE_DEBUG,
                levels, 1, D3D11_SDK_VERSION, &device, nullptr, &context), "create D3D11 WARP with debug layer");
            Check(context.As(&context1), "query context1 for ranged native CBs");
            Check(device.As(&messages), "query D3D11 debug message queue");
            std::cout << "DEVICE=WARP feature_level=11_0 debug_layer=on\n";
        }

        ComPtr<ID3D11Buffer> Buffer(UINT bytes, UINT bind, const void* initial = nullptr, UINT stride = 0) const
        {
            D3D11_BUFFER_DESC desc{ bytes, D3D11_USAGE_DEFAULT, bind, 0, 0, stride };
            if (stride) desc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
            if (bind == D3D11_BIND_CONSTANT_BUFFER && !initial) {
                desc.Usage = D3D11_USAGE_DYNAMIC;
                desc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
            }
            const D3D11_SUBRESOURCE_DATA data{ initial, 0, 0 };
            ComPtr<ID3D11Buffer> result;
            Check(device->CreateBuffer(&desc, initial ? &data : nullptr, &result), "create buffer");
            return result;
        }

        template <class T, size_t N>
        ComPtr<ID3D11ShaderResourceView> Structured(const std::array<T, N>& values) const
        {
            const auto buffer = Buffer(static_cast<UINT>(sizeof(values)), D3D11_BIND_SHADER_RESOURCE, values.data(), sizeof(T));
            ComPtr<ID3D11ShaderResourceView> result;
            Check(device->CreateShaderResourceView(buffer.Get(), nullptr, &result), "create structured SRV");
            return result;
        }

        ComPtr<ID3D11VertexShader> Vertex(ID3DBlob* shader) const
        {
            ComPtr<ID3D11VertexShader> result;
            Check(device->CreateVertexShader(shader->GetBufferPointer(), shader->GetBufferSize(), nullptr, &result), "create VS");
            return result;
        }

        bool DebugClean() const
        {
            size_t problems = 0;
            const auto count = messages->GetNumStoredMessages();
            for (UINT64 i = 0; i < count; ++i) {
                SIZE_T size = 0;
                Check(messages->GetMessage(i, nullptr, &size), "size debug message");
                std::vector<std::byte> bytes(size);
                const auto message = reinterpret_cast<D3D11_MESSAGE*>(bytes.data());
                Check(messages->GetMessage(i, message, &size), "read debug message");
                if (message->Severity <= D3D11_MESSAGE_SEVERITY_WARNING) {
                    ++problems;
                    std::cout << "D3D11[" << message->ID << "]: " << message->pDescription << '\n';
                }
            }
            const auto discarded = messages->GetNumMessagesDiscardedByMessageCountLimit();
            std::cout << std::format("D3D11_DEBUG messages={} warnings_errors_including_hazards={} discarded={}\n", count, problems, discarded);
            return problems == 0 && discarded == 0;
        }
    };

    struct Map
    {
        const Gpu& gpu;
        ComPtr<ID3D11Texture2D> texture, staging;
        ComPtr<ID3D11DepthStencilView> target;
        using Image = std::vector<uint32_t>;

        explicit Map(const Gpu& host) : gpu(host)
        {
            D3D11_TEXTURE2D_DESC desc{ Extent * 2, Extent * 2, Mips, Slices, DXGI_FORMAT_R24G8_TYPELESS, { 1, 0 },
                D3D11_USAGE_DEFAULT, D3D11_BIND_DEPTH_STENCIL | D3D11_BIND_SHADER_RESOURCE, 0, 0 };
            Check(gpu.device->CreateTexture2D(&desc, nullptr, &texture), "create native depth array");
            target = View(Mip, Slice);
            desc.BindFlags = 0;
            desc.Usage = D3D11_USAGE_STAGING;
            desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
            Check(gpu.device->CreateTexture2D(&desc, nullptr, &staging), "create depth readback array");
        }

        ComPtr<ID3D11DepthStencilView> View(UINT mip, UINT first, UINT size = 1) const
        {
            D3D11_DEPTH_STENCIL_VIEW_DESC desc{};
            desc.Format = DXGI_FORMAT_D24_UNORM_S8_UINT;
            desc.ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2DARRAY;
            desc.Texture2DArray = { mip, first, size };
            ComPtr<ID3D11DepthStencilView> result;
            Check(gpu.device->CreateDepthStencilView(texture.Get(), &desc, &result), "create native DSV");
            return result;
        }

        Image Read(UINT mip = Mip, UINT slice = Slice) const
        {
            gpu.context->CopyResource(staging.Get(), texture.Get());
            const auto subresource = D3D11CalcSubresource(mip, slice, Mips);
            const UINT size = (Extent * 2) >> mip;
            Image result(size * size);
            D3D11_MAPPED_SUBRESOURCE data{};
            Check(gpu.context->Map(staging.Get(), subresource, D3D11_MAP_READ, 0, &data), "read D24S8");
            for (UINT y = 0; y < size; ++y)
                std::memcpy(result.data() + size * y, static_cast<const std::byte*>(data.pData) + data.RowPitch * y, size * sizeof(uint32_t));
            gpu.context->Unmap(staging.Get(), subresource);
            return result;
        }

        static float Depth(uint32_t packed) { return static_cast<float>(packed & 0xffffff) / 16777215.f; }
    };

    void CheckClears(const Gpu& gpu, const Map& map)
    {
        const auto target = Sun::Describe(map.target.Get());
        Require(target.resource.Get() == map.texture.Get() && target.mip == Mip && target.firstSlice == Slice && target.slices == 1,
            "Describe must identify the physical mip and slice");
        const Map other(gpu);
        const auto alias = map.View(Mip, Slice), broader = map.View(Mip, Slice - 1, 2);
        const auto wrongMip = map.View(0, Slice), wrongSlice = map.View(Mip, Slice - 1);
        Sun::Clears clears;
        auto clear = [&](ID3D11DepthStencilView* view, UINT flags, float depth) {
            gpu.context->ClearDepthStencilView(view, flags, depth, Stencil);
            clears.Observe(view, flags, depth);
        };
        const auto reject = [&](std::string_view label) { Require(clears.Fresh(target) == 0, label); };
        reject("no native clear");
        clear(wrongMip.Get(), D3D11_CLEAR_DEPTH, 1);
        reject("wrong mip must not grant clear admission");
        clear(wrongSlice.Get(), D3D11_CLEAR_DEPTH, 1);
        reject("wrong slice must not grant clear admission");
        clear(other.target.Get(), D3D11_CLEAR_DEPTH, 1);
        reject("different resource must not grant clear admission");
        clear(alias.Get(), D3D11_CLEAR_STENCIL, 1);
        reject("stencil-only clear must not grant clear admission");
        clear(alias.Get(), D3D11_CLEAR_DEPTH, .75f);
        reject("wrong native clear value must not grant clear admission");
        clear(broader.Get(), D3D11_CLEAR_DEPTH, 1);
        const auto fresh = clears.Fresh(target);
        Require(fresh != 0 && clears.Fresh(Sun::Describe(broader.Get())) == 0, "array clear covers a physical single-slice target only");
        // MainScope destroys the producer window (including its Clears) on exit. The viewed
        // depth resource can survive into the next frame, but the proof cannot follow it.
        const Sun::Clears nextProducer;
        Require(nextProducer.Fresh(target) == 0, "a new producer's clear history must be empty");
        clear(alias.Get(), D3D11_CLEAR_STENCIL, 0);
        clear(other.target.Get(), D3D11_CLEAR_DEPTH, .75f);
        Require(clears.Fresh(target) == fresh, "stencil-only/other resource must not replace the depth stamp");
        clear(alias.Get(), D3D11_CLEAR_DEPTH, .75f);
        reject("latest matching wrong depth invalidates an older matching clear");
        clear(alias.Get(), D3D11_CLEAR_DEPTH, 1);
        const auto refreshed = clears.Fresh(target);
        Require(refreshed > fresh, "latest exact subresource clear refreshes the stamp");
        const auto copy = [&](UINT mip, UINT slice) {
            const auto source = other.View(mip, slice);
            gpu.context->ClearDepthStencilView(source.Get(), D3D11_CLEAR_DEPTH | D3D11_CLEAR_STENCIL, .625f, Stencil);
            const auto subresource = D3D11CalcSubresource(mip, slice, Mips);
            gpu.context->CopySubresourceRegion(map.texture.Get(), subresource, 0, 0, 0, other.texture.Get(), subresource, nullptr);
            clears.Overwrite(map.texture.Get(), subresource);
        };
        copy(0, Slice);
        copy(Mip, Slice - 1);
        Require(clears.Fresh(target) == refreshed, "writes to a different mip or slice must not revoke clear proof");
        copy(Mip, Slice);
        reject("a native copy into the same subresource revokes clear proof");
        Require(std::abs(Map::Depth(map.Read().front()) - .625f) <= Tolerance, "the native depth overwrite must really execute");
        std::cout << "CLEAR_ADMISSION=PASS same-subresource,covering-range,stencil-only,wrong-depth,wrong-mip,wrong-slice,other-resource,other-producer,depth-overwrite\n";
    }

    struct NativePipeline
    {
        const Gpu& gpu;
        const Map& map;
        ComPtr<ID3D11VertexShader> originalVS, meshVS;
        ComPtr<ID3D11PixelShader> originalPS;
        ComPtr<ID3D11InputLayout> layout;
        ComPtr<ID3D11Buffer> sceneVertices, sceneIndices;
        ComPtr<ID3D11RasterizerState> originalRaster, twoSided;
        ComPtr<ID3D11DepthStencilState> lessEqual;
        ComPtr<ID3D11BlendState> blend;
        std::array<ComPtr<ID3D11Buffer>, ConstantSlots.size()> originalCBs, meshCBs;
        ComPtr<ID3D11Buffer> perFrameCB;
        std::array<ComPtr<ID3D11ShaderResourceView>, ViewSlots.size()> originalViews;
        static constexpr std::array<UINT, 3> Offsets{ 16, 32, 48 };
        static constexpr UINT Size = 16, VertexStride = sizeof(XMFLOAT3), VertexOffset = 0, IndexOffset = 2, StencilRef = 0x3c;
        static constexpr D3D11_PRIMITIVE_TOPOLOGY Topology = D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP;
        static constexpr std::array<float, 4> BlendFactor{ .125f, .25f, .5f, 1.f };
        static constexpr UINT SampleMask = UINT32_MAX;

        NativePipeline(const Gpu& host, const Map& shadowMap) : gpu(host), map(shadowMap)
        {
            const auto production = CompileProduction();
            meshVS = gpu.Vertex(production.Get());
            const auto vertex = CompileFixture("float4 main(float3 clip : POSITION) : SV_Position { return float4(clip,1); }", "vs_5_0");
            originalVS = gpu.Vertex(vertex.Get());
            const auto pixel = CompileFixture("float4 main() : SV_Target { return float4(1,0,1,1); }", "ps_5_0");
            Check(gpu.device->CreatePixelShader(pixel->GetBufferPointer(), pixel->GetBufferSize(), nullptr, &originalPS), "create sentinel PS");
            const D3D11_INPUT_ELEMENT_DESC position{ "POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0 };
            Check(gpu.device->CreateInputLayout(&position, 1, vertex->GetBufferPointer(), vertex->GetBufferSize(), &layout), "create sentinel IA layout");
            // A native depth-only draw seeds nearer and farther scene depths (0.25, 0.8125).
            constexpr XMFLOAT3 v[]{ { -1, 1, 1.f / 6 }, { 3, 1, 1.f / 6 }, { -1, -3, 1.f / 6 },
                { -1, 1, 11.f / 12 }, { 3, 1, 11.f / 12 }, { -1, -3, 11.f / 12 } };
            constexpr uint16_t indices[]{ 0, 0, 1, 2, 3, 4, 5 };
            sceneVertices = gpu.Buffer(sizeof(v), D3D11_BIND_VERTEX_BUFFER, v);
            sceneIndices = gpu.Buffer(sizeof(indices), D3D11_BIND_INDEX_BUFFER, indices);
            D3D11_RASTERIZER_DESC raster{};
            raster.FillMode = D3D11_FILL_SOLID;
            raster.CullMode = D3D11_CULL_FRONT;
            raster.DepthClipEnable = raster.ScissorEnable = TRUE;
            Check(gpu.device->CreateRasterizerState(&raster, &originalRaster), "create native rasterizer");
            raster.CullMode = D3D11_CULL_NONE;
            Check(gpu.device->CreateRasterizerState(&raster, &twoSided), "create two-sided rasterizer");
            lessEqual = DepthState(D3D11_COMPARISON_LESS_EQUAL);
            D3D11_BLEND_DESC bd{};
            bd.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
            Check(gpu.device->CreateBlendState(&bd, &blend), "create native blend state");
            for (auto& cb : originalCBs) cb = gpu.Buffer(1024, D3D11_BIND_CONSTANT_BUFFER);
            perFrameCB = gpu.Buffer(sizeof(NativePerFrame), D3D11_BIND_CONSTANT_BUFFER);
            meshCBs[0] = gpu.Buffer(static_cast<UINT>(Sun::Packet{}.emitter.size()), D3D11_BIND_CONSTANT_BUFFER);
            meshCBs[1] = gpu.Buffer(sizeof(Sun::Projection), D3D11_BIND_CONSTANT_BUFFER);
            meshCBs[2] = gpu.Buffer(sizeof(Sun::DrawControl), D3D11_BIND_CONSTANT_BUFFER);
            for (UINT i = 0; i < originalViews.size(); ++i) originalViews[i] = gpu.Structured(std::array{ i });
        }

        ComPtr<ID3D11DepthStencilState> DepthState(D3D11_COMPARISON_FUNC func) const
        {
            D3D11_DEPTH_STENCIL_DESC desc{};
            desc.DepthEnable = TRUE;
            desc.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ALL;
            desc.DepthFunc = func;
            ComPtr<ID3D11DepthStencilState> result;
            Check(gpu.device->CreateDepthStencilState(&desc, &result), "create native depth state");
            return result;
        }

        void BindAndSeed() const
        {
            const auto ctx = gpu.context.Get();
            ctx->OMSetRenderTargets(0, nullptr, map.target.Get());
            ctx->OMSetBlendState(blend.Get(), BlendFactor.data(), SampleMask);
            ctx->OMSetDepthStencilState(lessEqual.Get(), StencilRef);
            ctx->RSSetViewports(1, &Port);
            ctx->RSSetState(twoSided.Get());
            ctx->IASetInputLayout(layout.Get());
            ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
            auto* vb = sceneVertices.Get();
            ctx->IASetVertexBuffers(0, 1, &vb, &VertexStride, &VertexOffset);
            ctx->IASetIndexBuffer(sceneIndices.Get(), DXGI_FORMAT_R16_UINT, IndexOffset);
            ctx->VSSetShader(originalVS.Get(), nullptr, 0);
            ctx->PSSetShader(nullptr, nullptr, 0);
            ctx->RSSetScissorRects(1, &NearRect);
            ctx->DrawIndexed(3, 0, 0);
            ctx->RSSetScissorRects(1, &FarRect);
            ctx->DrawIndexed(3, 3, 0);

            ctx->IASetPrimitiveTopology(Topology);
            ctx->RSSetState(originalRaster.Get());
            ctx->RSSetScissorRects(1, &Whole);
            ctx->PSSetShader(originalPS.Get(), nullptr, 0);
            for (size_t i = 0; i < ConstantSlots.size(); ++i) {
                auto* cb = originalCBs[i].Get();
                gpu.context1->VSSetConstantBuffers1(ConstantSlots[i], 1, &cb, &Offsets[i], &Size);
            }
            auto* b12 = perFrameCB.Get();
            ctx->VSSetConstantBuffers(12, 1, &b12);
            for (size_t i = 0; i < ViewSlots.size(); ++i) {
                auto* view = originalViews[i].Get();
                ctx->VSSetShaderResources(ViewSlots[i], 1, &view);
            }
            CheckBindings(lessEqual.Get());
        }

        void CheckBindings(ID3D11DepthStencilState* expectedDepth) const
        {
            const auto ctx = gpu.context.Get();
            ComPtr<ID3D11VertexShader> vs;
            ComPtr<ID3D11PixelShader> ps;
            ComPtr<ID3D11RasterizerState> rs;
            ctx->VSGetShader(&vs, nullptr, nullptr);
            ctx->PSGetShader(&ps, nullptr, nullptr);
            ctx->RSGetState(&rs);
            Require(vs.Get() == originalVS.Get() && ps.Get() == originalPS.Get() && rs.Get() == originalRaster.Get(), "VS/PS/RS restore");
            ComPtr<ID3D11InputLayout> currentLayout;
            D3D11_PRIMITIVE_TOPOLOGY topology{};
            ComPtr<ID3D11Buffer> vb, ib;
            UINT stride{}, vertexOffset{}, indexOffset{};
            DXGI_FORMAT indexFormat{};
            ctx->IAGetInputLayout(&currentLayout);
            ctx->IAGetPrimitiveTopology(&topology);
            ctx->IAGetVertexBuffers(0, 1, &vb, &stride, &vertexOffset);
            ctx->IAGetIndexBuffer(&ib, &indexFormat, &indexOffset);
            Require(currentLayout.Get() == layout.Get() && topology == Topology && vb.Get() == sceneVertices.Get() && stride == VertexStride &&
                vertexOffset == VertexOffset && ib.Get() == sceneIndices.Get() && indexFormat == DXGI_FORMAT_R16_UINT && indexOffset == IndexOffset, "IA restore");
            for (size_t i = 0; i < ConstantSlots.size(); ++i) {
                ComPtr<ID3D11Buffer> cb;
                UINT offset{}, size{};
                gpu.context1->VSGetConstantBuffers1(ConstantSlots[i], 1, &cb, &offset, &size);
                Require(cb.Get() == originalCBs[i].Get() && offset == Offsets[i] && size == Size,
                    std::format("VS b{} pointer/range restore ({},{})", ConstantSlots[i], offset, size));
            }
            {
                ComPtr<ID3D11Buffer> cb12;
                ctx->VSGetConstantBuffers(12, 1, &cb12);
                Require(cb12.Get() == perFrameCB.Get(), "VS b12 PerFrame must remain bound");
            }
            for (size_t i = 0; i < ViewSlots.size(); ++i) {
                ComPtr<ID3D11ShaderResourceView> view;
                ctx->VSGetShaderResources(ViewSlots[i], 1, &view);
                Require(view.Get() == originalViews[i].Get(), std::format("VS t{} restore", ViewSlots[i]));
            }
            std::array<ID3D11RenderTargetView*, D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT> colors{};
            ComPtr<ID3D11DepthStencilView> depth;
            ComPtr<ID3D11DepthStencilState> state;
            ComPtr<ID3D11BlendState> currentBlend;
            std::array<float, 4> factor{};
            UINT refs{}, mask{};
            ctx->OMGetRenderTargets(static_cast<UINT>(colors.size()), colors.data(), &depth);
            bool noColor = true;
            for (auto* rtv : colors) if (rtv) { rtv->Release(); noColor = false; }
            ctx->OMGetDepthStencilState(&state, &refs);
            ctx->OMGetBlendState(&currentBlend, factor.data(), &mask);
            Require(noColor && depth.Get() == map.target.Get() && state.Get() == expectedDepth && refs == StencilRef &&
                currentBlend.Get() == blend.Get() && factor == BlendFactor && mask == SampleMask, "OM/DSV/depth state/blend unchanged");
            D3D11_VIEWPORT viewport{};
            D3D11_RECT rect{};
            UINT ports = 1, rects = 1;
            ctx->RSGetViewports(&ports, &viewport);
            ctx->RSGetScissorRects(&rects, &rect);
            Require(ports == 1 && viewport.TopLeftX == Port.TopLeftX && viewport.TopLeftY == Port.TopLeftY && viewport.Width == Port.Width &&
                viewport.Height == Port.Height && viewport.MinDepth == Port.MinDepth && viewport.MaxDepth == Port.MaxDepth && rects == 1 &&
                rect.left == Whole.left && rect.top == Whole.top && rect.right == Whole.right && rect.bottom == Whole.bottom,
                "viewport/scissor unchanged");
        }

        uint32_t Submit(Route route, const Sun::Views& views, const Sun::Projection& projection, const Sun::Packet& packet,
            ID3D11DepthStencilState* expectedDepth = nullptr, float centerDepth = .5f) const
        {
            if (route == Route::NativeSunDepth) {
                constexpr float unit = 1.f / Extent;
                NativePerFrame pf{};
                pf.cameraPosAdjust = { CameraOrigin.x, CameraOrigin.y, CameraOrigin.z, 1.f };
                pf.cameraViewProj._11 = unit * projection.xyToClip.x;
                pf.cameraViewProj._14 = (16.f + CameraOrigin.x - Absolute.x) * unit * projection.xyToClip.x + projection.xyToClip.z;
                pf.cameraViewProj._22 = unit * projection.xyToClip.y;
                pf.cameraViewProj._24 = (15.f + CameraOrigin.y - Absolute.y) * unit * projection.xyToClip.y + projection.xyToClip.w;
                pf.cameraViewProj._33 = unit * projection.depthToClip.x;
                pf.cameraViewProj._34 = (centerDepth + (CameraOrigin.z - Absolute.z) * unit) * projection.depthToClip.x + projection.depthToClip.y;
                pf.cameraViewProj._44 = 1.f;
                D3D11_MAPPED_SUBRESOURCE mapped{};
                Check(gpu.context->Map(perFrameCB.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped), "map perFrameCB");
                std::memcpy(mapped.pData, &pf, sizeof(pf));
                gpu.context->Unmap(perFrameCB.Get(), 0);
            }
            const Sun::Resources resources{ meshVS.Get(), meshCBs[0].Get(), meshCBs[1].Get(), meshCBs[2].Get() };
            const auto count = route == Route::NativeSunDepth ?
                Sun::Draw(gpu.context.Get(), resources, views, projection, std::span(&packet, 1), originalRaster.Get(), twoSided.Get()) : 0u;
            CheckBindings(expectedDepth ? expectedDepth : lessEqual.Get());
            return count;
        }
    };

    struct MeshInput
    {
        std::array<Particle, MainSlot + Quota> particles{};
        std::array<ComPtr<ID3D11ShaderResourceView>, ViewSlots.size()> buffers;
        Sun::Packet packet;

        explicit MeshInput(const Gpu& gpu)
        {
            particles[MainSlot] = { Absolute, 2, {}, 4, .75f, { 1, 1, 1 }, Emitter, {} };
            std::array<Mesh::Asset::Vertex, 7> vertices{};
            vertices[1].position = { -2, 4, -4 };
            vertices[2].position = { 0, 4, -4 };
            vertices[3].position = { -2, 0, -4 };
            vertices[4].position = { -.125f, -2, 4 };
            vertices[5].position = { 2, -2, 8 };
            vertices[6].position = { 1, -6, 12 };
            const std::array triangles{ XMUINT4{}, XMUINT4{ 1, 2, 3, 0 }, XMUINT4{ 4, 6, 5, 0 } }; // opposite winding
            const std::array draws{ XMUINT4{}, XMUINT4{ 1, 2, 0, 1 } };
            Mesh::Config config{};
            config.valid = true;
            config.axisScale = { 2, 1, .5f };
            std::array<Mesh::EmitterGpu, Emitter + 1> metadata{};
            metadata[Emitter] = Mesh::BuildEmitterGpu(config, {}, AuxSlot, Quota, MainSlot, Emitter, MeshGeneration, Frame, MainToken);
            std::array<Mesh::State, AuxSlot + Quota> states{};
            states[AuxSlot].rotation = { 0, 0, .7071067812f, .7071067812f }; // +90 degrees about Z
            states[AuxSlot].valid = 1;
            buffers = { gpu.Structured(particles), gpu.Structured(vertices), gpu.Structured(triangles), gpu.Structured(metadata),
                gpu.Structured(states), gpu.Structured(draws) };
            // ABI-only fields used by the VS (other fields remain zero): GPUParticles::EmitterData, 304 B.
            constexpr XMFLOAT4 keys[]{ { .5f, 0, 0, 0 }, { 1, 0, 0, 0 }, { 3, 0, 0, 0 }, { 4, 0, 0, 0 } };
            std::memcpy(packet.emitter.data() + 64, keys, sizeof(keys));
            std::memcpy(packet.emitter.data() + 200, &Quota, sizeof(Quota));
            std::memcpy(packet.emitter.data() + 224, &MainSlot, sizeof(MainSlot));
            std::memcpy(packet.emitter.data() + 236, &Emitter, sizeof(Emitter));
            const auto stamp = metadata[Emitter].publication;
            packet.draw = { { stamp.x, stamp.y, stamp.z, stamp.w }, { Quota * 2, 0, 0, 0 } };
        }

        Sun::Views Views() const
        {
            Sun::Views result{};
            for (size_t i = 0; i < result.size(); ++i) result[i] = buffers[i].Get();
            return result;
        }
    };

    Sun::Projection MakeProjection(float centerDepth, bool clamp = false)
    {
        // Author a native world-to-(UV, window depth) matrix, never the viewport inverse.
        constexpr float unit = 1.f / Extent;
        const XMFLOAT4X4 native{ unit, 0, 0, 0, 0, unit, 0, 0, 0, 0, unit, 0,
            (16.f - Absolute.x) * unit, (15.f - Absolute.y) * unit, centerDepth - Absolute.z * unit, 1 };
        Sun::Projection result{};
        Require(Sun::MakeProjection(native, Extent, Extent, Port, clamp, result), "production viewport projection");
        return result;
    }

    struct Vertex { double x, y, z; };
    // Hand-authored window-space expectations for the fixture: independent of MakeProjection and the VS.
    constexpr Vertex Expected[][3] = { { { 10, 9, .40625 }, { 10, 15, .40625 }, { 16, 9, .40625 } },
        { { 19, 14.625, .59375 }, { 25, 18, .78125 }, { 19, 21, .6875 } } };

    bool Contains(const D3D11_RECT& rect, UINT x, UINT y)
    {
        return x >= static_cast<UINT>(rect.left) && x < static_cast<UINT>(rect.right) &&
            y >= static_cast<UINT>(rect.top) && y < static_cast<UINT>(rect.bottom);
    }

    void CheckGeometry(const Map::Image& pixels, bool clamp = false)
    {
        std::array<UINT, 2> visible{};
        UINT nearKept = 0, farReplaced = 0, nativeClear = 0;
        const auto cross = [](const Vertex& a, const Vertex& b, double x, double y) { return (b.x - a.x) * (y - a.y) - (b.y - a.y) * (x - a.x); };
        for (UINT y = 0; y < Extent; ++y) for (UINT x = 0; x < Extent; ++x) {
            const auto packed = pixels[y * Extent + x];
            Require(packed >> 24 == Stencil, "the native stencil plane was modified");
            const bool nearScene = Contains(NearRect, x, y), farScene = Contains(FarRect, x, y);
            const double scene = nearScene ? .25 : farScene ? .8125 : 1.;
            double depth = scene;
            bool edge = false, covered = false;
            for (size_t i = 0; i < 2; ++i) {
                const auto& [a, b, c] = Expected[i];
                const double area = cross(a, b, c.x, c.y);
                const double u = cross(b, c, x + .5, y + .5) / area, v = cross(c, a, x + .5, y + .5) / area;
                const double w = 1 - u - v;
                const double inward = std::min({ u, v, w });
                if (inward < -.002) continue;
                if (inward <= .002) { edge = true; continue; } // D3D edge ties are not our oracle.
                covered = true;
                const double particle = clamp ? Port.MinDepth : u * a.z + v * b.z + w * c.z;
                if (particle < scene) {
                    depth = particle;
                    ++visible[i];
                    if (farScene) ++farReplaced;
                } else if (nearScene) ++nearKept;
            }
            if (edge) continue;
            if (!covered && scene == 1) ++nativeClear;
            const float actual = Map::Depth(packed);
            if (std::abs(actual - depth) > Tolerance)
                throw std::runtime_error(std::format("{} window ({},{}) expected {:.7f}, got {:.7f}", clamp ? "clamped" : "normal", x, y, depth, actual));
        }
        Require(visible[0] >= 8 && visible[1] >= 10 && farReplaced >= 4 && nativeClear >= 900 && (clamp || nearKept == 4), "geometry witness counts");
        std::cout << std::format("GEOMETRY_{}=PASS triangle_writes={},{} nearer_native_kept={} farther_native_replaced={} untouched_clear={}\n",
            clamp ? "CLAMPED" : "WINDOW", visible[0], visible[1], nearKept, farReplaced, nativeClear);
    }

    void CheckUtilityComparison(const Gpu& gpu, const Map& map)
    {
        constexpr auto code = R"(
Texture2DArray<float> depthMap : register(t0);
SamplerComparisonState utilitySampler : register(s0);
cbuffer Receiver : register(b0) { float4 rays[8]; };
RWBuffer<float> visibility : register(u0);
[numthreads(8,1,1)] void main(uint3 index : SV_DispatchThreadID) {
    float4 ray = rays[index.x];
    float reference = ray.w < 0 ? depthMap.Load(int4(ray.xyz, 0)) : ray.w;
    visibility[index.x] = depthMap.SampleCmpLevelZero(utilitySampler, float3((ray.xy + .5)/32, ray.z), reference);
})";
        const auto bytecode = CompileFixture(code, "cs_5_0");
        ComPtr<ID3D11ComputeShader> query;
        Check(gpu.device->CreateComputeShader(bytecode->GetBufferPointer(), bytecode->GetBufferSize(), nullptr, &query), "create Utility comparison query");
        D3D11_SHADER_RESOURCE_VIEW_DESC vd{};
        vd.Format = DXGI_FORMAT_R24_UNORM_X8_TYPELESS;
        vd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2DARRAY;
        vd.Texture2DArray = { Mip, 1, Slice - 1, 2 }; // view-relative slice 1 == physical slice 2
        ComPtr<ID3D11ShaderResourceView> view;
        Check(gpu.device->CreateShaderResourceView(map.texture.Get(), &vd, &view), "create depth comparison SRV");
        D3D11_SAMPLER_DESC sd{};
        sd.Filter = D3D11_FILTER_COMPARISON_MIN_MAG_MIP_POINT;
        sd.ComparisonFunc = D3D11_COMPARISON_LESS_EQUAL;
        sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
        sd.MaxAnisotropy = 1;
        sd.MaxLOD = D3D11_FLOAT32_MAX;
        ComPtr<ID3D11SamplerState> sampler;
        Check(gpu.device->CreateSamplerState(&sd, &sampler), "create Utility comparison sampler");
        // The shader takes Utility's comparison value (positionLS.z - receiver bias), or the exact texel for the tie.
        constexpr std::array rays{ XMFLOAT4{ 13, 10, 1, .5f }, XMFLOAT4{ 13, 10, 1, .5f - .125f }, XMFLOAT4{ 13, 10, 1, -1 },
            XMFLOAT4{ 17, 13, 1, .5f }, XMFLOAT4{ 13, 10, 0, .5f }, XMFLOAT4{ 11, 10, 1, .375f },
            XMFLOAT4{ 21, 18, 1, .75f }, XMFLOAT4{ 21, 18, 1, .55f } };
        constexpr std::array<float, 8> expected{ 0, 1, 1, 1, 1, 0, 0, 1 };
        const auto constants = gpu.Buffer(sizeof(rays), D3D11_BIND_CONSTANT_BUFFER, rays.data());
        const auto output = gpu.Buffer(sizeof(expected), D3D11_BIND_UNORDERED_ACCESS);
        D3D11_UNORDERED_ACCESS_VIEW_DESC ud{};
        ud.Format = DXGI_FORMAT_R32_FLOAT;
        ud.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
        ud.Buffer.NumElements = static_cast<UINT>(expected.size());
        ComPtr<ID3D11UnorderedAccessView> uav;
        Check(gpu.device->CreateUnorderedAccessView(output.Get(), &ud, &uav), "create comparison output UAV");
        const auto ctx = gpu.context.Get();
        ctx->OMSetRenderTargets(0, nullptr, nullptr); // test reader runs after the depth producer; no DSV/SRV alias hazard.
        ctx->CSSetShader(query.Get(), nullptr, 0);
        auto* cb = constants.Get();
        auto* sr = view.Get();
        auto* ss = sampler.Get();
        auto* u = uav.Get();
        ctx->CSSetConstantBuffers(0, 1, &cb);
        ctx->CSSetShaderResources(0, 1, &sr);
        ctx->CSSetSamplers(0, 1, &ss);
        ctx->CSSetUnorderedAccessViews(0, 1, &u, nullptr);
        ctx->Dispatch(1, 1, 1);
        ctx->ClearState();
        D3D11_BUFFER_DESC read{ sizeof(expected), D3D11_USAGE_STAGING, 0, D3D11_CPU_ACCESS_READ, 0, 0 };
        ComPtr<ID3D11Buffer> staging;
        Check(gpu.device->CreateBuffer(&read, nullptr, &staging), "create comparison readback");
        ctx->CopyResource(staging.Get(), output.Get());
        D3D11_MAPPED_SUBRESOURCE data{};
        Check(ctx->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &data), "map comparison readback");
        std::array<float, expected.size()> result{};
        std::memcpy(result.data(), data.pData, sizeof(result));
        ctx->Unmap(staging.Get(), 0);
        for (size_t i = 0; i < result.size(); ++i) Require(result[i] == expected[i], std::format("Utility comparison ray {} got {}", i, result[i]));
        std::cout << "UTILITY_COMPARE=PASS dimming=0 lit=1 equality=1 gap=1 other-slice=1 native-occluder=0 gradient=0,1\n";
    }

    void Run(const Gpu& gpu)
    {
        const Map map(gpu);
        CheckClears(gpu, map);
        const NativePipeline pipeline(gpu, map);
        const MeshInput mesh(gpu);
        const auto views = mesh.Views();
        const auto reset = [&] { gpu.context->ClearDepthStencilView(map.target.Get(), D3D11_CLEAR_DEPTH | D3D11_CLEAR_STENCIL, 1, Stencil); };
        for (UINT slice = 0; slice < Slices; ++slice) for (UINT mip = 0; mip < Mips; ++mip) {
            if (slice == Slice && mip == Mip) continue;
            const auto sentinel = map.View(mip, slice);
            gpu.context->ClearDepthStencilView(sentinel.Get(), D3D11_CLEAR_DEPTH | D3D11_CLEAR_STENCIL,
                .90625f + .015625f * static_cast<float>(slice), static_cast<UINT8>(0x20 + slice));
        }
        std::array<Map::Image, Slices * Mips> before{};
        for (UINT slice = 0; slice < Slices; ++slice) for (UINT mip = 0; mip < Mips; ++mip)
            if (slice != Slice || mip != Mip) before[D3D11CalcSubresource(mip, slice, Mips)] = map.Read(mip, slice);
        reset();
        pipeline.BindAndSeed();
        const auto scene = map.Read();
        Require(std::abs(Map::Depth(scene[10 * Extent + 11]) - .25f) <= Tolerance &&
            std::abs(Map::Depth(scene[18 * Extent + 21]) - .8125f) <= Tolerance && Map::Depth(scene[13 * Extent + 17]) == 1,
            "native scene seeding must actually write depths");

        const auto projection = MakeProjection(.5f);
        const auto native = Classify(true, false, true, true);
        Require(native == Route::NativeSunDepth, "CastShadows On opaque Mesh must select native depth");
        for (const auto& [cast, volume, isMesh, opaque, expected] : {
                 std::tuple{ false, false, true, true, Route::None }, { false, false, true, false, Route::None },
                 { false, true, true, true, Route::None }, { true, false, true, false, Route::Transmittance },
                 { true, true, true, true, Route::Transmittance }, { true, false, false, true, Route::Transmittance } }) {
            const auto route = Classify(cast, volume, isMesh, opaque);
            Require(route == expected && pipeline.Submit(route, views, projection, mesh.packet) == 0 && map.Read() == scene,
                "CastShadows Off or transmittance route must not submit or touch native depth");
        }
        std::cout << "ROUTE=PASS opaque=native translucent/volume/non-mesh=transmittance off=none\n";
        const auto always = pipeline.DepthState(D3D11_COMPARISON_ALWAYS);
        gpu.context->OMSetDepthStencilState(always.Get(), NativePipeline::StencilRef);
        Require(pipeline.Submit(native, views, projection, mesh.packet, always.Get()) == 0 && map.Read() == scene,
            "incompatible native depth comparison must reject");
        gpu.context->OMSetDepthStencilState(pipeline.lessEqual.Get(), NativePipeline::StencilRef);
        const auto reject = [&](const Sun::Packet& packet, const Sun::Views& resources, std::string_view label) {
            Require(pipeline.Submit(native, resources, projection, packet) == 1, "GPU negative control must submit the packet");
            Require(map.Read() == scene, label);
        };
        auto stale = mesh.packet;
        stale.draw.publication.y ^= 1;
        reject(stale, views, "wrong publication generation high word wrote native depth");
        stale = mesh.packet;
        ++stale.draw.publication.z;
        reject(stale, views, "wrong publication frame wrote native depth");
        auto particles = mesh.particles;
        particles[MainSlot].life = particles[MainSlot].maxLife;
        const auto dead = gpu.Structured(particles);
        auto invalidViews = views;
        invalidViews[0] = dead.Get();
        reject(mesh.packet, invalidViews, "dead particle wrote native depth");
        particles = mesh.particles;
        particles[MainSlot].emitterIndex = 0;
        const auto foreign = gpu.Structured(particles);
        invalidViews[0] = foreign.Get();
        reject(mesh.packet, invalidViews, "foreign emitter particle wrote native depth");
        std::cout << "NO_WRITES=PASS incompatible-depth,stale-generation,stale-frame,dead-particle,foreign-emitter\n";

        Require(pipeline.Submit(native, views, MakeProjection(-.5f), mesh.packet, nullptr, -.5f) == 1 && map.Read() == scene, "unclamped near plane must clip");
        Require(pipeline.Submit(native, views, MakeProjection(-.5f, true), mesh.packet, nullptr, -.5f) == 1, "submit near-clamped Mesh");
        CheckGeometry(map.Read(), true);
        reset();
        pipeline.BindAndSeed();
        Require(pipeline.Submit(native, views, projection, mesh.packet) == 1, "submit live native Mesh");
        const auto written = map.Read();
        CheckGeometry(written);
        for (UINT slice = 0; slice < Slices; ++slice) for (UINT mip = 0; mip < Mips; ++mip)
            if (slice != Slice || mip != Mip)
                Require(map.Read(mip, slice) == before[D3D11CalcSubresource(mip, slice, Mips)], "untargeted physical depth subresource changed");
        std::cout << std::format("DEPTH_READBACK mip={} physical_slice={} A={:.7f} B={:.7f} gap={:.7f} native_near={:.7f} other_subresources=unchanged\n",
            Mip, Slice, Map::Depth(written[10 * Extent + 13]), Map::Depth(written[18 * Extent + 21]), Map::Depth(written[13 * Extent + 17]),
            Map::Depth(written[10 * Extent + 11]));
        std::cout << "STATE=PASS VS/PS,IA,VS-ranged-b0/b1/b4,VS-t0/t11..15,RS,OM/DSV,viewport,scissor\n";
        CheckUtilityComparison(gpu, map);
    }
}

int main()
{
    try {
        const Gpu gpu;
        try { Run(gpu); }
        catch (...) { gpu.DebugClean(); throw; }
        Require(gpu.DebugClean(), "D3D11 debug layer not clean");
        std::cout << "MESH_SUN_SHADOW_WARP=PASS\n";
    } catch (const std::exception& error) {
        std::cout << "MESH_SUN_SHADOW_WARP=FAIL: " << error.what() << '\n';
        return 1;
    }
    return 0;
}
