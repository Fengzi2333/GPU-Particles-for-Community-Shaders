// Standalone D3D11 WARP host: exercise GPUParticlesSunShadow::Capture + MeshSunShadowProbeCS (Modes 0, 1, 2).
#define NOMINMAX
#include <windows.h>
#include <d3d11sdklayers.h>
#include <d3dcompiler.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <format>
#include <iostream>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include "GPUParticlesMeshAsset.h"
#include "GPUParticlesMeshGpu.h"
#include "GPUParticlesShadowRoute.h"
#include "GPUParticlesTransmittanceData.h"
#include "GPUParticlesSunShadowCapture.h"

namespace
{
    namespace Sun = GPUParticlesSunShadow;
    namespace Mesh = GPUParticlesMesh;
    using namespace DirectX;
    using Microsoft::WRL::ComPtr;

    constexpr UINT Extent = 32, Mips = 2, Slices = 3, Mip = 1, Slice = 2;
    constexpr UINT Emitter = 1, MainSlot = 2, AuxSlot = 1, Quota = 1;
    constexpr uint64_t MeshGeneration = 0xbeefcafe12345678ull;
    constexpr UINT MainToken = 0x7631;
    constexpr XMFLOAT3 Absolute{ 100.f, 200.f, 50.f };
    constexpr D3D11_VIEWPORT Port{ 0, 0, 32, 32, 0.f, 1.f };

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
    static_assert(sizeof(Particle) == 64);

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

    struct alignas(16) UtilityPerTechnique
    {
        XMFLOAT4 vposOffset;
        XMFLOAT4 shadowSampleParam;
        XMFLOAT4 endSplitDistances;
        XMFLOAT4 startSplitDistances;
        XMFLOAT4 focusShadowFadeParam;
    };
    static_assert(sizeof(UtilityPerTechnique) == 80);

    struct alignas(16) UtilityPerGeometry
    {
        XMFLOAT4 debugColor;
        XMFLOAT4 propertyColor;
        XMFLOAT4 alphaTestRef;
        XMFLOAT4 shadowLightParam;
        XMFLOAT4 focusShadowMapProj[12];
        XMFLOAT4 shadowMapProj[9];
    };
    static_assert(sizeof(UtilityPerGeometry) == 400);

    struct Gpu
    {
        ComPtr<ID3D11Device> device;
        ComPtr<ID3D11DeviceContext> context;
        ComPtr<ID3D11InfoQueue> messages;

        Gpu()
        {
            constexpr D3D_FEATURE_LEVEL levels[]{ D3D_FEATURE_LEVEL_11_0 };
            Check(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, D3D11_CREATE_DEVICE_DEBUG,
                levels, 1, D3D11_SDK_VERSION, &device, nullptr, &context), "create WARP");
            Check(device.As(&messages), "query info queue");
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
            std::cout << "D3D11_DEBUG warnings_errors_including_hazards=" << problems << '\n';
            return problems == 0;
        }
    };

    void RunRouteCheck()
    {
        using GPUParticlesShadows::Classify;
        using GPUParticlesShadows::Route;
        using GPUParticlesTransmittance::SubmissionStatus;
        // Verify Opaque Mesh routes to NativeSunDepth and does not classify as eligible L4 caster.
        Require(Classify(true, false, true, true) == Route::NativeSunDepth, "Opaque Mesh must route to NativeSunDepth");
        Require(Classify(true, false, true, false) == Route::Transmittance, "Translucent Mesh must route to Transmittance");
        Require(Classify(true, true, false, true) == Route::Transmittance, "Volume must route to Transmittance");
        Require(SubmissionStatus::NoEligibleCasters != SubmissionStatus::InputsUnavailable, "NoEligibleCasters must be distinct");
        std::cout << "L4_ROUTE_CLASSIFICATION=PASS\n";
    }

    void RunProbeScenarios(const Gpu& gpu)
    {
        // Create shadow depth array texture + DSV + SRV.
        D3D11_TEXTURE2D_DESC td{ Extent * 2, Extent * 2, Mips, Slices, DXGI_FORMAT_R24G8_TYPELESS, { 1, 0 },
            D3D11_USAGE_DEFAULT, D3D11_BIND_DEPTH_STENCIL | D3D11_BIND_SHADER_RESOURCE, 0, 0 };
        ComPtr<ID3D11Texture2D> shadowTex;
        Check(gpu.device->CreateTexture2D(&td, nullptr, &shadowTex), "create shadowTex");
        D3D11_DEPTH_STENCIL_VIEW_DESC dsvd{ DXGI_FORMAT_D24_UNORM_S8_UINT, D3D11_DSV_DIMENSION_TEXTURE2DARRAY };
        dsvd.Texture2DArray = { Mip, Slice, 1 };
        ComPtr<ID3D11DepthStencilView> shadowDSV;
        Check(gpu.device->CreateDepthStencilView(shadowTex.Get(), &dsvd, &shadowDSV), "create shadowDSV");
        D3D11_SHADER_RESOURCE_VIEW_DESC srvd{ DXGI_FORMAT_R24_UNORM_X8_TYPELESS, D3D11_SRV_DIMENSION_TEXTURE2DARRAY };
        srvd.Texture2DArray = { Mip, 1, Slice, 1 };
        ComPtr<ID3D11ShaderResourceView> shadowSRV;
        Check(gpu.device->CreateShaderResourceView(shadowTex.Get(), &srvd, &shadowSRV), "create shadowSRV");

        // Create scene depth texture (all pixels at ground z = 0.75) and mask RT texture.
        D3D11_TEXTURE2D_DESC sd{ 64, 64, 1, 1, DXGI_FORMAT_R32_FLOAT, { 1, 0 },
            D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE, 0, 0 };
        std::vector<float> sceneData(64 * 64, 0.75f);
        D3D11_SUBRESOURCE_DATA sinit{ sceneData.data(), 64 * sizeof(float), 0 };
        ComPtr<ID3D11Texture2D> sceneTex;
        Check(gpu.device->CreateTexture2D(&sd, &sinit, &sceneTex), "create sceneTex");
        ComPtr<ID3D11ShaderResourceView> sceneSRV;
        Check(gpu.device->CreateShaderResourceView(sceneTex.Get(), nullptr, &sceneSRV), "create sceneSRV");

        D3D11_TEXTURE2D_DESC md{ 64, 64, 1, 1, DXGI_FORMAT_R8G8B8A8_UNORM, { 1, 0 },
            D3D11_USAGE_DEFAULT, D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE, 0, 0 };
        ComPtr<ID3D11Texture2D> maskTex;
        Check(gpu.device->CreateTexture2D(&md, nullptr, &maskTex), "create maskTex");
        ComPtr<ID3D11RenderTargetView> maskRTV;
        Check(gpu.device->CreateRenderTargetView(maskTex.Get(), nullptr, &maskRTV), "create maskRTV");

        // Compile production MeshSunShadowVS.hlsl.
        ComPtr<ID3DBlob> vsBlob{ static_cast<ID3DBlob*>(Util::CompileShaderBlob(L"Data\\Shaders\\GPUParticles\\MeshSunShadowVS.hlsl", {}, "vs_5_0")) };
        Require(vsBlob != nullptr, "compile MeshSunShadowVS");
        ComPtr<ID3D11VertexShader> meshVS;
        Check(gpu.device->CreateVertexShader(vsBlob->GetBufferPointer(), vsBlob->GetBufferSize(), nullptr, &meshVS), "create meshVS");

        // Setup Mesh inputs: one triangle at world (100, 200, 50) -> shadow UV (0.5, 0.5), z = 0.4.
        std::array<Particle, MainSlot + Quota> particles{};
        particles[MainSlot] = { Absolute, 2.f, {}, 4.f, 1.f, { 1, 1, 1 }, Emitter, {} };
        std::array<Mesh::Asset::Vertex, 4> vertices{};
        vertices[1].position = { -8.f, -8.f, 0.f };
        vertices[2].position = { 8.f, -8.f, 0.f };
        vertices[3].position = { 0.f, 8.f, 0.f };
        const std::array triangles{ XMUINT4{}, XMUINT4{ 1, 2, 3, 0 } };
        const std::array draws{ XMUINT4{}, XMUINT4{ 1, 1, 0, 1 } };
        Mesh::Config config{}; config.valid = true; config.axisScale = { 1, 1, 1 };
        std::array<Mesh::EmitterGpu, Emitter + 1> metadata{};
        metadata[Emitter] = Mesh::BuildEmitterGpu(config, {}, AuxSlot, Quota, MainSlot, Emitter, MeshGeneration, 10, MainToken);
        std::array<Mesh::State, AuxSlot + Quota> states{};
        states[AuxSlot].rotation = { 0, 0, 0, 1 }; states[AuxSlot].valid = 1;
        Sun::Views views{
            gpu.Structured(particles).Get(), gpu.Structured(vertices).Get(), gpu.Structured(triangles).Get(),
            gpu.Structured(metadata).Get(), gpu.Structured(states).Get(), gpu.Structured(draws).Get()
        };
        // Keep owning ComPtrs alive.
        std::array<ComPtr<ID3D11ShaderResourceView>, 6> ownedViews;
        ownedViews[0] = gpu.Structured(particles);
        ownedViews[1] = gpu.Structured(vertices);
        ownedViews[2] = gpu.Structured(triangles);
        ownedViews[3] = gpu.Structured(metadata);
        ownedViews[4] = gpu.Structured(states);
        ownedViews[5] = gpu.Structured(draws);
        for (size_t i = 0; i < 6; ++i) views[i] = ownedViews[i].Get();

        Sun::Packet packet{};
        constexpr XMFLOAT4 keys[]{ { 1, 0, 0, 0 }, { 1, 0, 0, 0 }, { 1, 0, 0, 0 }, { 1, 0, 0, 0 } };
        std::memcpy(packet.emitter.data() + 64, keys, sizeof(keys));
        std::memcpy(packet.emitter.data() + 200, &Quota, sizeof(Quota));
        std::memcpy(packet.emitter.data() + 224, &MainSlot, sizeof(MainSlot));
        std::memcpy(packet.emitter.data() + 236, &Emitter, sizeof(Emitter));
        const auto stamp = metadata[Emitter].publication;
        packet.draw = { { stamp.x, stamp.y, stamp.z, stamp.w }, { 1, 0, 0, 0 } };

        constexpr float unit = 1.f / Extent;
        const XMFLOAT4X4 worldToShadow{ unit, 0, 0, 0, 0, unit, 0, 0, 0, 0, unit, 0,
            (16.f - Absolute.x) * unit, (16.f - Absolute.y) * unit, 0.4f - Absolute.z * unit, 1.f };
        Sun::Projection proj{};
        Require(Sun::MakeProjection(worldToShadow, Extent, Extent, Port, false, proj), "MakeProjection");

        // Setup b12 (CameraViewProj maps positionRel into clip space matching worldToShadow, CameraPosAdjust = Absolute).
        NativePerFrame b12Data{};
        b12Data.cameraViewProj._11 = 2.f / Extent;
        b12Data.cameraViewProj._22 = -2.f / Extent;
        b12Data.cameraViewProj._33 = 1.f / Extent;
        b12Data.cameraViewProj._34 = 0.4f;
        b12Data.cameraViewProj._44 = 1.f;
        // Make CameraViewProjInverse map NDC (0,0,0.75) -> positionMS = (0,0,0), so absWorld = Absolute + (0,0,0) -> shadow UV (0.5,0.5), z=0.4!
        XMStoreFloat4x4(&b12Data.cameraViewProjInverse, XMMatrixIdentity());
        b12Data.cameraPosAdjust = { Absolute.x, Absolute.y, Absolute.z, 1.f };
        b12Data.dr1 = { 1, 1, 1, 1 };
        b12Data.dr2 = { 1, 1, 1, 1 };
        const auto b12Buf = gpu.Buffer(sizeof(b12Data), D3D11_BIND_CONSTANT_BUFFER, &b12Data);
        NativePerFrame offB12Data = b12Data;
        offB12Data.cameraViewProj._14 = 10.f; // clip outside [-1,1]
        const auto offB12Buf = gpu.Buffer(sizeof(offB12Data), D3D11_BIND_CONSTANT_BUFFER, &offB12Data);

        UtilityPerTechnique utilTech{};
        utilTech.endSplitDistances = { 1.f, 1.f, 1.f, 1.f };
        const auto utilB0 = gpu.Buffer(sizeof(utilTech), D3D11_BIND_CONSTANT_BUFFER, &utilTech);

        // Utility.hlsl reads transpose(ShadowMapProj[0]) * float4(positionMS, 1).
        // worldToShadow maps (Absolute + positionMS) -> (0.5, 0.5, 0.4).
        // So positionMS = (0,0,0) -> (0.5, 0.5, 0.4) -> row 3 of row-major / col 3 of col-major is (0.5, 0.5, 0.4).
        // Utility PerGeometry uses float4x3 ShadowMapProj[3] (3 columns of 4 rows = 12 floats).
        UtilityPerGeometry utilGeom{};
        utilGeom.alphaTestRef = { 0, 0.01f, 0.01f, 0 };
        utilGeom.shadowLightParam = { 1, 1, 1000000.f, 1 };
        utilGeom.shadowMapProj[0] = { unit, 0, 0, 0.5f };
        utilGeom.shadowMapProj[1] = { 0, unit, 0, 0.5f };
        utilGeom.shadowMapProj[2] = { 0, 0, unit, 0.7f }; // receiver z = 0.7 > stored 0.4 -> shadowed!
        const auto utilB2 = gpu.Buffer(sizeof(utilGeom), D3D11_BIND_CONSTANT_BUFFER, &utilGeom);

        auto emitterCB = gpu.Buffer(sizeof(packet.emitter), D3D11_BIND_CONSTANT_BUFFER);
        auto projCB = gpu.Buffer(sizeof(proj), D3D11_BIND_CONSTANT_BUFFER);
        auto drawCB = gpu.Buffer(sizeof(packet.draw), D3D11_BIND_CONSTANT_BUFFER);
        D3D11_RASTERIZER_DESC rd{}; rd.FillMode = D3D11_FILL_SOLID; rd.CullMode = D3D11_CULL_NONE; rd.DepthClipEnable = TRUE;
        ComPtr<ID3D11RasterizerState> twoSided;
        Check(gpu.device->CreateRasterizerState(&rd, &twoSided), "create raster");
        D3D11_DEPTH_STENCIL_DESC dsd{}; dsd.DepthEnable = TRUE; dsd.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ALL; dsd.DepthFunc = D3D11_COMPARISON_LESS_EQUAL;
        ComPtr<ID3D11DepthStencilState> dsState;
        Check(gpu.device->CreateDepthStencilState(&dsd, &dsState), "create dsState");

        const auto ctx = gpu.context.Get();
        Sun::Capture cap;
        const UINT sub = D3D11CalcSubresource(Mip, Slice, Mips);

        // Scenario 1: Healthy write + Utility hit -> ExecutedNonzeroDelta, cmpVis=0, actualMask=0.
        Require(cap.Request(100), "request 1");
        ctx->ClearDepthStencilView(shadowDSV.Get(), D3D11_CLEAR_DEPTH, 1.f, 0);
        ctx->OMSetRenderTargets(0, nullptr, shadowDSV.Get());
        ctx->OMSetDepthStencilState(dsState.Get(), 0);
        ctx->RSSetViewports(1, &Port);
        ctx->RSSetState(twoSided.Get());
        auto* b12Raw = b12Buf.Get();
        ctx->VSSetConstantBuffers(12, 1, &b12Raw);
        cap.BeginProducerCascade(gpu.device.Get(), ctx, 100, 0, shadowTex.Get(), sub, Extent, Extent, Mip, Slice,
            td.Format, srvd.Format, Port, false, proj, packet, views, twoSided.Get(), twoSided.Get());
        const UINT draws1 = Sun::Draw(ctx, { meshVS.Get(), emitterCB.Get(), projCB.Get(), drawCB.Get() },
            views, proj, std::span(&packet, 1), twoSided.Get(), twoSided.Get());
        cap.EndProducerCascade(ctx, draws1);
        ctx->OMSetRenderTargets(0, nullptr, nullptr);
        cap.RunProducerAudit(ctx, 100, &worldToShadow);
        cap.BeforeUtilityDraw(ctx, 100, 3, shadowSRV.Get(), sceneSRV.Get(), utilB0.Get(), utilB2.Get(), b12Raw,
            false, {}, 64, 64);
        const float black[4]{ 0, 0, 0, 1 };
        ctx->ClearRenderTargetView(maskRTV.Get(), black);
        ctx->OMSetRenderTargets(1, maskRTV.GetAddressOf(), nullptr);
        cap.AfterUtilityDraw(gpu.device.Get(), ctx, 100);
        ctx->OMSetRenderTargets(0, nullptr, nullptr);
        cap.FinishLateAndSubmitReadback(ctx, 100);
        for (uint32_t f = 101; f <= 200 && cap.InFlight(); ++f) { ctx->Flush(); cap.Poll(ctx, f); if (cap.InFlight()) Sleep(1); }
        if (cap.GetStatus() != Sun::Capture::Status::ExecutedNonzeroDelta) {
            std::cout << cap.Report() << '\n';
        }
        Require(cap.GetStatus() == Sun::Capture::Status::ExecutedNonzeroDelta, "Scenario 1 must be ExecutedNonzeroDelta");
        Require(cap.Output().counts3.x > 0 && cap.Output().counts4.w == 0, "Scenario 1 must write depth with 0 overwrites");
        Require(cap.Output().receiverInfo.x == 1 && cap.Output().receiverInfo.y == 1 && cap.Output().receiverMaskEval.x == 0.f,
            "Scenario 1 must find ground receiver in written footprint with cmpVis=0");
        Require(cap.Output().markers.z == Sun::Capture::Mode2Marker && cap.Output().actualMaskSample.x == 0.f,
            "Scenario 1 must read actualMask=0");
        std::cout << "SCENARIO_1_HEALTHY=PASS aabbCloser=" << cap.Output().counts3.x << "\n";

        // Scenario 2: Producer zero-write (clipped out) -> ExecutedZeroDelta.
        Sun::Projection offProj{};
        XMFLOAT4X4 offMat = worldToShadow;
        offMat._41 += 10.f; // outside [-1,1]
        Require(Sun::MakeProjection(offMat, Extent, Extent, Port, false, offProj), "MakeProjection off");
        Require(cap.Request(200), "request 2");
        ctx->ClearDepthStencilView(shadowDSV.Get(), D3D11_CLEAR_DEPTH, 1.f, 0);
        ctx->OMSetRenderTargets(0, nullptr, shadowDSV.Get());
        auto* offB12Raw = offB12Buf.Get();
        ctx->VSSetConstantBuffers(12, 1, &offB12Raw);
        cap.BeginProducerCascade(gpu.device.Get(), ctx, 200, 0, shadowTex.Get(), sub, Extent, Extent, Mip, Slice,
            td.Format, srvd.Format, Port, false, offProj, packet, views, twoSided.Get(), twoSided.Get());
        const UINT draws2 = Sun::Draw(ctx, { meshVS.Get(), emitterCB.Get(), projCB.Get(), drawCB.Get() },
            views, offProj, std::span(&packet, 1), twoSided.Get(), twoSided.Get());
        cap.EndProducerCascade(ctx, draws2);
        ctx->OMSetRenderTargets(0, nullptr, nullptr);
        cap.RunProducerAudit(ctx, 200, &offMat);
        cap.FinishLateAndSubmitReadback(ctx, 200);
        for (uint32_t f = 201; f <= 300 && cap.InFlight(); ++f) { ctx->Flush(); cap.Poll(ctx, f); if (cap.InFlight()) Sleep(1); }
        Require(cap.GetStatus() == Sun::Capture::Status::ExecutedZeroDelta, "Scenario 2 must be ExecutedZeroDelta");
        Require(cap.Output().counts3.x == 0 && cap.Output().counts1.z > 0, "Scenario 2 must report rejXY > 0");
        Require(!cap.Utility().beforeExecuted && cap.Utility().skipReason == "NotObserved", "Scenario 2 Utility must be NotObserved");
        std::cout << "SCENARIO_2_ZERO_WRITE=PASS rejXY=" << cap.Output().counts1.z << "\n";

        // Scenario 3: Producer wrote depth, then cleared/overwritten before Utility -> overwrittenBeforeUtility > 0, cmpVis=1.
        Require(cap.Request(300), "request 3");
        ctx->ClearDepthStencilView(shadowDSV.Get(), D3D11_CLEAR_DEPTH, 1.f, 0);
        ctx->OMSetRenderTargets(0, nullptr, shadowDSV.Get());
        ctx->VSSetConstantBuffers(12, 1, &b12Raw);
        cap.BeginProducerCascade(gpu.device.Get(), ctx, 300, 0, shadowTex.Get(), sub, Extent, Extent, Mip, Slice,
            td.Format, srvd.Format, Port, false, proj, packet, views, twoSided.Get(), twoSided.Get());
        const UINT draws3 = Sun::Draw(ctx, { meshVS.Get(), emitterCB.Get(), projCB.Get(), drawCB.Get() },
            views, proj, std::span(&packet, 1), twoSided.Get(), twoSided.Get());
        cap.EndProducerCascade(ctx, draws3);
        ctx->OMSetRenderTargets(0, nullptr, nullptr);
        cap.RunProducerAudit(ctx, 300, &worldToShadow);
        ctx->ClearDepthStencilView(shadowDSV.Get(), D3D11_CLEAR_DEPTH, 1.f, 0); // overwrite!
        cap.BeforeUtilityDraw(ctx, 300, 3, shadowSRV.Get(), sceneSRV.Get(), utilB0.Get(), utilB2.Get(), b12Raw,
            false, {}, 64, 64);
        cap.FinishLateAndSubmitReadback(ctx, 300);
        for (uint32_t f = 301; f <= 400 && cap.InFlight(); ++f) { ctx->Flush(); cap.Poll(ctx, f); if (cap.InFlight()) Sleep(1); }
        Require(cap.GetStatus() == Sun::Capture::Status::ExecutedNonzeroDelta, "Scenario 3 must be ExecutedNonzeroDelta");
        Require(cap.Output().counts4.w > 0 && cap.Output().receiverMaskEval.x == 1.f,
            "Scenario 3 must detect overwrite before Utility and cmpVis=1");
        std::cout << "SCENARIO_3_OVERWRITE=PASS overwritten=" << cap.Output().counts4.w << "\n";
    }
}

int main()
{
    try {
        RunRouteCheck();
        const Gpu gpu;
        Util::TestDevice() = gpu.device.Get();
        RunProbeScenarios(gpu);
        Require(gpu.DebugClean(), "D3D11 debug layer must have 0 warnings/errors");
        std::cout << "MESH_SUN_SHADOW_DIAGNOSTIC_WARP=PASS\n";
        return 0;
    } catch (const std::exception& e) {
        std::cout << "MESH_SUN_SHADOW_DIAGNOSTIC_WARP=FAIL: " << e.what() << '\n';
        return 1;
    }
}
