// Standalone WARP host for the actual L4 Producer, not a second drawing implementation.
#define NOMINMAX
#include <d3d11.h>
#include <d3d11sdklayers.h>
#include <d3dcompiler.h>
#include <wrl/client.h>
#include <atomic>
#include <cstdarg>
#include <filesystem>
#include <format>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <iterator>
#include <optional>
#include <span>
#include <string_view>
#include <utility>

#include "Utils/ShaderBytecodeCache.h"
#include "GPUParticlesCross.h"
#include "GPUParticlesMeshAsset.h"
#include "GPUParticlesMeshGpu.h"
#include "GPUParticlesRibbon.h"
#include "GPUParticlesTransmittance.h"

namespace globals
{
    struct ProbeState
    {
        std::atomic_bool enablePartialPrecision{}, enableAvoidFlowControl{};
        const std::vector<std::pair<std::string, std::string>> defines;
        const auto* GetDefines() const { return &defines; }
        bool IsDeveloperMode() const { return false; }
    } *const state = [] { static ProbeState value; return &value; }();
    struct ProbeShaderCache { bool IsDiskCache() const { return false; } }
        *const shaderCache = [] { static ProbeShaderCache value; return &value; }();
    namespace d3d { ID3D11Device* device = nullptr; }
}
namespace DX
{
    void ThrowIfFailed(HRESULT result)
    {
        if (FAILED(result)) throw std::runtime_error(std::format("HRESULT {:#010x}", static_cast<uint32_t>(result)));
    }
}
namespace logger
{
    template<class... Args> void info(std::string_view text, Args&&... args)
    {
        std::cout << std::vformat(text, std::make_format_args(args...)) << '\n';
    }
    template<class... Args> void warn(std::string_view text, Args&&... args) { info(text, args...); }
    template<class... Args> void error(std::string_view text, Args&&... args) { info(text, args...); }
    template<class... Args> void debug(std::string_view text, Args&&... args)
    {
        if (text.starts_with("Compiling ") || text.starts_with("Shader logs:")) info(text, args...);
    }
}
namespace Util
{
    #include "production_shader_compiler.inc"
}

namespace
{
    using namespace DirectX;
    using namespace GPUParticlesTransmittance;
    using Microsoft::WRL::ComPtr;
    using DX::ThrowIfFailed;

    constexpr Configuration Shape{ 16, 16, 16 };
    constexpr float CenterU = 8.5f / 16, CenterV = 7.5f / 16;
    constexpr float PlaneDepth = 53.f / 128;  // strictly inside a layer, not at an endpoint
    constexpr double Ln2 = .69314718055994530942;
    constexpr uint32_t EmitterQuota = 2, CrossEpoch = 0x1234;
    constexpr uint32_t RibbonGenLow = 0x123456, RibbonGenHigh = 0x91827;
    constexpr uint32_t MeshGenLow = 0x423456, MeshGenHigh = 0x47182;
    constexpr uint32_t MeshMainToken = 0x7364;
    constexpr uint32_t RetiredOpaqueBit = 1, WrapFlag = 2;

    void Require(bool passed, std::string_view what)
    {
        if (!passed) throw std::runtime_error(std::string(what));
    }

    // The root GPUParticles class needs the game; freeze just its existing upload ABI here.
    struct Particle {
        XMFLOAT3 position; float life;
        XMFLOAT3 velocity; float maxLife;
        float size; XMFLOAT3 color;
        uint32_t emitterIndex; XMFLOAT3 padding;
    };
    struct RenderRow {
        XMFLOAT4 sizeKeys[4], colorKeys[4], position, softParams;
        XMUINT4 slotParams;
        XMFLOAT4 uvScale, lightParams, baseOpacity, emission, parameters;
        XMUINT4 textures;
    };
    static_assert(sizeof(Particle) == 64 && offsetof(Particle, emitterIndex) == 48);
    static_assert(sizeof(RenderRow) == 272 && offsetof(RenderRow, parameters) == 240 && offsetof(RenderRow, textures) == 256);

    struct Receiver { XMFLOAT3 world; uint32_t cascade; };
    struct Ray { float u, v; };
    constexpr std::array Rays{ Ray{ CenterU, CenterV }, Ray{ CenterU + 3.f / 16, CenterV }, Ray{ 2.5f / 16, 13.5f / 16 } };
    enum class Travel { Forward, Reverse, Side };

    XMFLOAT3 World(Ray ray, float depth, Travel travel)
    {
        return travel == Travel::Side ? XMFLOAT3{ depth, ray.u, ray.v } : XMFLOAT3{ ray.u, ray.v, depth };
    }
    Light MakeLight(uint32_t frame, Travel travel)
    {
        static const int Sun = 0, Directional = 0;
        Light light{};
        light.frame = frame;
        light.generation = 0xa00000000ull + frame;
        light.sun = &Sun;
        light.directional = &Directional;
        light.travel = travel == Travel::Side ? XMFLOAT3{ 1, 0, 0 } : XMFLOAT3{ 0, 0, travel == Travel::Reverse ? -1.f : 1.f };
        const auto worldToUV = travel == Travel::Side ? XMMatrixSet(
            0, 0, 1, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 1) : XMMatrixIdentity();
        for (UINT c = 0; c < 2; ++c) {
            const auto projection = worldToUV * XMMatrixTranslation(0, float(c) / 16, 0);
            XMStoreFloat4x4(&light.projection[c], projection);
            XMStoreFloat4x4(&light.inverse[c], XMMatrixInverse(nullptr, projection));
        }
        return light;
    }

    struct Gpu
    {
        ComPtr<ID3D11Device> device;
        ComPtr<ID3D11DeviceContext> context;
        ComPtr<ID3D11InfoQueue> messages;
        ComPtr<ID3D11ComputeShader> query;

        Gpu()
        {
            ThrowIfFailed(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, D3D11_CREATE_DEVICE_DEBUG,
                nullptr, 0, D3D11_SDK_VERSION, &device, nullptr, &context));
            ThrowIfFailed(device.As(&messages));
            globals::d3d::device = device.Get();
            query.Attach(static_cast<ID3D11ComputeShader*>(Util::CompileShader(L"Data\\Shaders\\universal-query.hlsl", {}, "cs_5_0")));
            Require(bool(query), "compile the GPU receiver fixture through the production entry");
        }
        template<class T> ComPtr<ID3D11Buffer> Array(std::span<const T> values, UINT bind = D3D11_BIND_SHADER_RESOURCE) const
        {
            Require(!values.empty(), "empty fixture buffer");
            D3D11_BUFFER_DESC desc{};
            desc.ByteWidth = static_cast<UINT>(values.size_bytes());
            desc.StructureByteStride = sizeof(T);
            desc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
            desc.BindFlags = bind;
            const D3D11_SUBRESOURCE_DATA data{ values.data(), 0, 0 };
            ComPtr<ID3D11Buffer> buffer;
            ThrowIfFailed(device->CreateBuffer(&desc, &data, &buffer));
            return buffer;
        }
        template<class T> ComPtr<ID3D11Buffer> Constant(const T& value) const
        {
            static_assert(sizeof(T) % 16 == 0);
            D3D11_BUFFER_DESC desc{};
            desc.ByteWidth = sizeof(T);
            desc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
            const D3D11_SUBRESOURCE_DATA data{ &value, 0, 0 };
            ComPtr<ID3D11Buffer> buffer;
            ThrowIfFailed(device->CreateBuffer(&desc, &data, &buffer));
            return buffer;
        }
        ComPtr<ID3D11ShaderResourceView> View(ID3D11Resource* resource) const
        {
            ComPtr<ID3D11ShaderResourceView> view;
            ThrowIfFailed(device->CreateShaderResourceView(resource, nullptr, &view));
            return view;
        }
        std::vector<float> Sample(Field field, const std::vector<Receiver>& receivers) const
        {
            const auto receiversBuffer = Array<Receiver>(receivers);
            const auto receiversView = View(receiversBuffer.Get());
            const auto constants = Constant(field.constants);
            std::vector<float> result(receivers.size(), -1.f);
            const auto output = Array<float>(result, D3D11_BIND_UNORDERED_ACCESS);
            ComPtr<ID3D11UnorderedAccessView> uav;
            ThrowIfFailed(device->CreateUnorderedAccessView(output.Get(), nullptr, &uav));
            auto* cb = constants.Get();
            auto* write = uav.Get();
            ID3D11ShaderResourceView* srvs[]{ field.prefix, receiversView.Get() };
            context->CSSetConstantBuffers(3, 1, &cb);
            context->CSSetShaderResources(0, 2, srvs);
            context->CSSetUnorderedAccessViews(0, 1, &write, nullptr);
            context->CSSetShader(query.Get(), nullptr, 0);
            context->Dispatch((static_cast<UINT>(receivers.size()) + 15) / 16, 1, 1);
            context->ClearState();

            D3D11_BUFFER_DESC desc{};
            output->GetDesc(&desc);
            desc.BindFlags = desc.MiscFlags = desc.StructureByteStride = 0;
            desc.Usage = D3D11_USAGE_STAGING;
            desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
            ComPtr<ID3D11Buffer> staging;
            ThrowIfFailed(device->CreateBuffer(&desc, nullptr, &staging));
            context->CopyResource(staging.Get(), output.Get());
            D3D11_MAPPED_SUBRESOURCE mapped{};
            ThrowIfFailed(context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped));
            std::memcpy(result.data(), mapped.pData, desc.ByteWidth);
            context->Unmap(staging.Get(), 0);
            return result;
        }
        using Prefix = std::array<std::array<double, Rays.size()>, 2 * Shape.layers>;
        Prefix Read(Field field) const
        {
            ComPtr<ID3D11Resource> resource;
            field.prefix->GetResource(&resource);
            ComPtr<ID3D11Texture2D> source;
            ThrowIfFailed(resource.As(&source));
            D3D11_TEXTURE2D_DESC desc{};
            source->GetDesc(&desc);
            Require(desc.Format == DXGI_FORMAT_R32_FLOAT && desc.MipLevels == 1 && desc.Width == Shape.width &&
                desc.Height == Shape.height && desc.ArraySize == 2 * Shape.layers, "published prefix texture shape");
            desc.BindFlags = 0;
            desc.Usage = D3D11_USAGE_STAGING;
            desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
            ComPtr<ID3D11Texture2D> staging;
            ThrowIfFailed(device->CreateTexture2D(&desc, nullptr, &staging));
            context->CopyResource(staging.Get(), source.Get());
            Prefix prefix{};
            for (UINT slice = 0; slice < desc.ArraySize; ++slice) {
                D3D11_MAPPED_SUBRESOURCE mapped{};
                ThrowIfFailed(context->Map(staging.Get(), slice, D3D11_MAP_READ, 0, &mapped));
                for (size_t ray = 0; ray < Rays.size(); ++ray) {
                    const auto x = static_cast<UINT>(Rays[ray].u * Shape.width);
                    const auto y = static_cast<UINT>(Rays[ray].v * Shape.height) + slice / Shape.layers;
                    const auto* texel = static_cast<const std::byte*>(mapped.pData) + mapped.RowPitch * y + sizeof(float) * x;
                    float scaled;
                    std::memcpy(&scaled, texel, sizeof(scaled));
                    prefix[slice][ray] = double(scaled) / TauScale;
                }
                context->Unmap(staging.Get(), slice);
            }
            return prefix;
        }
        void CheckDebug() const
        {
            UINT errors = 0, warnings = 0;
            for (UINT64 i = 0; i < messages->GetNumStoredMessages(); ++i) {
                SIZE_T size = 0;
                ThrowIfFailed(messages->GetMessage(i, nullptr, &size));
                std::vector<std::byte> bytes(size);
                auto* msg = reinterpret_cast<D3D11_MESSAGE*>(bytes.data());
                ThrowIfFailed(messages->GetMessage(i, msg, &size));
                if (msg->Severity <= D3D11_MESSAGE_SEVERITY_WARNING) {
                    std::cout << "D3D11 " << msg->ID << ": " << msg->pDescription << '\n';
                    if (msg->Severity <= D3D11_MESSAGE_SEVERITY_ERROR || std::string_view(msg->pDescription).find("hazard") != std::string_view::npos)
                        ++errors;
                    else ++warnings;
                }
            }
            std::cout << "D3D11_ERRORS_OR_HAZARDS=" << errors << " WARNINGS=" << warnings << '\n';
            Require(errors == 0, "D3D11 debug layer reported an error or resource hazard");
        }
    };

    RenderRow Material(uint32_t emitter, uint32_t base, uint32_t count, float size, double tau)
    {
        RenderRow row{};
        for (auto& key : row.sizeKeys) key.x = size;
        const float ages[]{ .125f, .25f, .75f, .875f }; // t=.5 -> alpha .5, not an endpoint
        for (UINT i = 0; i < 4; ++i) row.colorKeys[i] = { .7f, .6f, .4f, ages[i] };
        row.slotParams = { UINT32_MAX, emitter, base, count };
        row.uvScale = { 1, 1, 0, 0 };
        row.baseOpacity = { .1f, .2f, .3f, .05f }; // display opacity is deliberately unlike shadow alpha
        row.emission = { .2f, .1f, .3f, 9.f };
        row.parameters.x = static_cast<float>(tau);
        row.textures = { UINT32_MAX, UINT32_MAX, UINT32_MAX, UINT32_MAX };
        return row;
    }
    Particle At(XMFLOAT3 position, uint32_t index, bool alive = true)
    {
        Particle out{};
        out.position = position;
        out.emitterIndex = index;
        out.life = alive ? .5f : 1.f;
        out.maxLife = out.size = 1.f;
        out.color = { .1f, .2f, .3f };
        return out;
    }
    SurfaceDraw Packet(SurfaceKind kind, const RenderRow& row, ID3D11ShaderResourceView* main)
    {
        SurfaceDraw packet{};
        packet.kind = kind;
        packet.views[0] = main;
        packet.constants.control = { row.slotParams.y, 0, row.slotParams.w, 0 };
        std::memcpy(packet.emitter.data() + 64, row.sizeKeys, sizeof(row.sizeKeys));
        std::memcpy(packet.emitter.data() + 128, row.colorKeys, sizeof(row.colorKeys));
        const auto put = [&](size_t offset, uint32_t value) { std::memcpy(packet.emitter.data() + offset, &value, sizeof(value)); };
        put(200, row.slotParams.w);  // maxParticles
        put(204, row.slotParams.x);  // textureIndex
        put(224, row.slotParams.z);  // slotBase
        put(236, row.slotParams.y);  // emitterIndex
        return packet;
    }

    struct Fixture
    {
        Input input;
        std::vector<ComPtr<ID3D11ShaderResourceView>> ownedViews;
        std::vector<SurfaceDraw> packets;
        explicit Fixture(uint32_t frame, uint32_t emitters, uint32_t slots, Travel travel)
        {
            input.identity.frame = frame;
            input.identity.emitters = emitters;
            input.identity.slots = slots;
            input.identity.particle = slots ? 0x200000000ull + frame : 0;
            input.identity.material = 0x300000000ull + frame;
            input.identity.assets = 0x400000000ull + frame;
            input.light = MakeLight(frame, travel);
        }
        ID3D11ShaderResourceView* Own(ComPtr<ID3D11ShaderResourceView> srv)
        {
            ownedViews.push_back(std::move(srv));
            return ownedViews.back().Get();
        }
        template<class T> ID3D11ShaderResourceView* Rows(const Gpu& gpu, std::span<const T> rows)
        {
            return Own(gpu.View(gpu.Array<T>(rows).Get()));
        }
        void Enable(uint32_t packetMask)
        {
            input.surfaces.clear();
            for (size_t i = 0; i < packets.size(); ++i)
                if (packetMask & (1u << i)) input.surfaces.push_back(packets[i]);
        }
    };
    struct SurfaceOptions
    {
        Travel travel = Travel::Forward;
        bool dead = false, repeat = false, stale = false, tiled = false;
        float depth = PlaneDepth;
    };

    Fixture Surface(const Gpu& gpu, uint32_t frame, SurfaceKind kind, SurfaceOptions options = {})
    {
        const bool ribbon = kind == SurfaceKind::Ribbon;
        Fixture fixture(frame, 2, ribbon ? 0 : 2 * EmitterQuota, options.travel);
        const auto center = World(Rays[0], options.depth, options.travel);
        std::array<Particle, 2 * EmitterQuota> particles{};
        std::array<RenderRow, 2> materials{};
        for (uint32_t emitter = 0; emitter < 2; ++emitter) {
            const uint32_t base = emitter * EmitterQuota;
            materials[emitter] = Material(emitter, ribbon ? 0 : base, ribbon ? 0 : EmitterQuota,
                ribbon ? .25f : .5f, (emitter ? 2 : 4) * Ln2);
            particles[base] = At(center, emitter, emitter == 0 || !options.dead);
            if (options.repeat && emitter == 1) particles[base + 1] = At(center, emitter);
        }
        if (options.tiled) {
            materials[1].textures.z = 1;
            materials[1].parameters.x = .1f; // not a valid numerical stand-in for the atlas
            const XMFLOAT4 texels[]{ { 12.f, 0, 0, 1 }, { 12.f, 0, 0, 1 },
                { static_cast<float>(4 * Ln2), 0, 0, 1 }, { static_cast<float>(8 * Ln2), 0, 0, 1 } };
            const D3D11_SUBRESOURCE_DATA initial[]{ { texels, 2 * sizeof(XMFLOAT4), 0 },
                { texels + 2, 2 * sizeof(XMFLOAT4), 0 } };
            D3D11_TEXTURE2D_DESC desc{};
            desc.Width = desc.ArraySize = 2;
            desc.Height = desc.MipLevels = desc.SampleDesc.Count = 1;
            desc.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
            desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
            ComPtr<ID3D11Texture2D> atlas;
            ThrowIfFailed(gpu.device->CreateTexture2D(&desc, initial, &atlas));
            fixture.input.identity.views[7] = fixture.Own(gpu.View(atlas.Get()));
        }
        if (!ribbon) fixture.input.identity.views[0] = fixture.Rows<Particle>(gpu, particles);
        fixture.input.identity.views[1] = fixture.Rows<RenderRow>(gpu, materials);
        for (const auto& row : materials) fixture.packets.push_back(Packet(kind, row, fixture.input.identity.views[0]));

        if (kind == SurfaceKind::Cross) {
            std::array<GPUParticlesCross::EmitterData, 2> metadata{};
            std::array<GPUParticlesCross::State, 2 * EmitterQuota> states{};
            for (uint32_t i = 0; i < 2; ++i) {
                metadata[i].modeParams = { 0, 0, 2, 0 };
                metadata[i].stateParams = { i * EmitterQuota, EmitterQuota, i * EmitterQuota, CrossEpoch };
                metadata[i].axisScale = { .5f, 1.f, .75f, 0 };
                metadata[i].identityParams.x = i;
            }
            for (auto& state : states) {
                // First XZ plane maps to XY; the second projects edge-on from +Z/-Z.
                state.baseOrientation = GPUParticlesCross::Euler({ 90, 0, 0 });
                state.valid = 1;
            }
            auto* emitterView = fixture.Rows<GPUParticlesCross::EmitterData>(gpu, metadata);
            auto* stateView = fixture.Rows<GPUParticlesCross::State>(gpu, states);
            for (auto& draw : fixture.packets) {
                draw.geometry = { 2, EmitterQuota, CrossEpoch, 0 };
                draw.constants.control.z = 2 * EmitterQuota;
                draw.views[4] = emitterView;
                draw.views[5] = stateView;
            }
            if (options.stale) ++fixture.packets[1].geometry.z;
        }
        if (ribbon) {
            // Prepared SourceHistory rows. No main-pool byte or SRV exists for either emitter.
            constexpr uint32_t HistoryQuota = 4;
            std::array<GPUParticlesRibbon::Endpoint, 2 * (HistoryQuota + 1)> endpoints{};
            std::array<GPUParticlesRibbon::Segment, 2 * HistoryQuota> segments{};
            std::array<GPUParticlesRibbon::EmitterData, 2> metadata{};
            for (uint32_t i = 0; i < 2; ++i) {
                auto& row = metadata[i];
                row.ranges = { i * (HistoryQuota + 1), HistoryQuota, 0, 0 };
                row.render = { i * (HistoryQuota + 1), i * HistoryQuota, 1, i };
                row.generation = { 31 + i, 1, RibbonGenLow, RibbonGenHigh };
                row.geometry = { 1, 2, .125f, 0 };
                row.reference = { 0, 0, 1 };
                row.uvMode = options.tiled && i == 1 ? 1u : 0u;
                row.publication = { frame, 0, 0, GPUParticlesRibbon::PublicationFlags(i) };
                for (uint32_t copy = 0; copy < (options.repeat && i == 1 ? 2u : 1u); ++copy) {
                    const auto first = row.render.x + 2 * copy;
                    auto& a = endpoints[first];
                    auto& b = endpoints[first + 1];
                    a.position = { center.x - .15625f, center.y, center.z };
                    b.position = { center.x + .15625f, center.y, center.z };
                    a.tangent = b.tangent = { 1, 0, 0 };
                    a.age = b.age = .5f;
                    a.arcHigh = .125f; b.arcHigh = .4375f;
                    b.normalizedLength = 1.f;
                    a.valid = 1; b.valid = i == 1 && options.dead ? 0u : 1u;
                    a.emitterDense = b.emitterDense = i;
                    a.next = first + 1; b.previous = first; b.connected = 1;
                    segments[row.render.y + copy] = { first, first + 1, 0, 1 };
                }
                auto& draw = fixture.packets[i];
                draw.geometry = { HistoryQuota, 1, RibbonGenLow, RibbonGenHigh };
                draw.ribbonPublication = { frame, 0, 0, row.publication.w };
                draw.constants.control.z = HistoryQuota;
                if (row.uvMode) draw.constants.control.y |= WrapFlag;
            }
            auto* endpointView = fixture.Rows<GPUParticlesRibbon::Endpoint>(gpu, endpoints);
            auto* segmentView = fixture.Rows<GPUParticlesRibbon::Segment>(gpu, segments);
            auto* emitterView = fixture.Rows<GPUParticlesRibbon::EmitterData>(gpu, metadata);
            for (auto& draw : fixture.packets) {
                draw.views[6] = endpointView; draw.views[7] = segmentView; draw.views[8] = emitterView;
            }
            if (options.stale) ++fixture.packets[1].geometry.w;
        }
        if (kind == SurfaceKind::Mesh) {
            using namespace GPUParticlesMesh;
            const Asset::Vertex vertices[]{
                { { -.45f, -.4f, 0 }, { 0, 0, 1 }, { 0, 0 }, { 1, 0, 0, 1 }, { .2f, .3f, .4f, .1f } },
                { { .45f, -.4f, 0 }, { 0, 0, 1 }, { 1, 0 }, { 1, 0, 0, 1 }, { .2f, .3f, .4f, .1f } },
                { { -.1f, .5f, 0 }, { 0, 0, 1 }, { .5f, 1 }, { 1, 0, 0, 1 }, { .2f, .3f, .4f, .1f } }
            };
            const XMUINT4 triangles[]{ { 0, 1, 2, 0 } }, rows[]{ { 0, 1, 0, 1 }, { 0, 1, 0, 1 } };
            std::array<EmitterGpu, 2> metadata{};
            std::array<State, 2 * EmitterQuota> states{};
            Config mesh{};
            mesh.valid = true;
            for (uint32_t i = 0; i < 2; ++i)
                metadata[i] = BuildEmitterGpu(mesh, {}, i * EmitterQuota, EmitterQuota, i * EmitterQuota, i,
                    (uint64_t(MeshGenHigh) << 32) | MeshGenLow, frame, MeshMainToken);
            for (auto& state : states) state.valid = 1;
            auto* vertexView = fixture.Rows<Asset::Vertex>(gpu, vertices);
            auto* triangleView = fixture.Rows<XMUINT4>(gpu, triangles);
            auto* emitterView = fixture.Rows<EmitterGpu>(gpu, metadata);
            auto* stateView = fixture.Rows<State>(gpu, states);
            auto* drawView = fixture.Rows<XMUINT4>(gpu, rows);
            for (auto& draw : fixture.packets) {
                draw.views[11] = vertexView; draw.views[12] = triangleView; draw.views[13] = emitterView;
                draw.views[14] = stateView; draw.views[15] = drawView;
                draw.constants.meshPublication = { MeshGenLow, MeshGenHigh, frame, MeshMainToken };
            }
            if (options.stale) ++fixture.packets[1].constants.meshPublication.y;
        }
        fixture.Enable(2);
        return fixture;
    }

    struct RibbonChainKernels
    {
        ComPtr<ID3D11ComputeShader> prepare, segments;
        RibbonChainKernels()
        {
            prepare.Attach(static_cast<ID3D11ComputeShader*>(Util::CompileShader(
                L"Data\\Shaders\\GPUParticles\\RibbonPrepareCS.hlsl", {}, "cs_5_0")));
            segments.Attach(static_cast<ID3D11ComputeShader*>(Util::CompileShader(
                L"Data\\Shaders\\GPUParticles\\RibbonSegmentsCS.hlsl", {}, "cs_5_0")));
            Require(prepare && segments, "compile the production Ribbon prepare and segment kernels");
        }
    };

    template<class T, size_t Count>
    std::array<T, Count> ReadRibbonRows(const Gpu& gpu, ID3D11Buffer* source)
    {
        D3D11_BUFFER_DESC desc{};
        source->GetDesc(&desc);
        Require(desc.StructureByteStride == sizeof(T) && desc.ByteWidth == Count * sizeof(T), "Ribbon readback shape");
        desc.BindFlags = desc.MiscFlags = desc.StructureByteStride = 0;
        desc.Usage = D3D11_USAGE_STAGING;
        desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        ComPtr<ID3D11Buffer> staging;
        ThrowIfFailed(gpu.device->CreateBuffer(&desc, nullptr, &staging));
        gpu.context->CopyResource(staging.Get(), source);
        D3D11_MAPPED_SUBRESOURCE mapped{};
        ThrowIfFailed(gpu.context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped));
        std::array<T, Count> rows{};
        std::memcpy(rows.data(), mapped.pData, desc.ByteWidth);
        gpu.context->Unmap(staging.Get(), 0);
        return rows;
    }

    Fixture ParticleChain(const Gpu& gpu, const RibbonChainKernels& kernels, uint32_t frame, bool wrongOwner, bool colorByLength = false)
    {
        using namespace GPUParticlesRibbon;
        constexpr uint32_t Emitter = 1, Dense = 0, Quota = 3, MainBase = 4;
        constexpr uint32_t ChainBase = 2, EndpointBase = 1, SegmentBase = 3;
        constexpr uint32_t Head = 1, Tail = 2;
        constexpr uint32_t GenerationLo = 37, GenerationHi = 9;
        constexpr float HalfLength = 5.f / 32;

        Fixture fixture(frame, Emitter + 1, MainBase + Quota, Travel::Forward);
        std::array<Particle, MainBase + Quota> main{};
        main[MainBase + Head] = At({ CenterU - HalfLength, CenterV, PlaneDepth }, Emitter);
        main[MainBase + Tail] = At({ CenterU + HalfLength, CenterV, PlaneDepth }, wrongOwner ? 0u : Emitter);
        auto& a = main[MainBase + Head];
        auto& b = main[MainBase + Tail];
        a.life = .75f; b.life = .25f;
        a.size = 3.f; b.size = .5f;
        b.color = { .9f, .6f, .8f }; // RGB is not an extinction input.
        auto* mainView = fixture.Rows<Particle>(gpu, main);
        fixture.input.identity.views[0] = mainView;
        const std::array materials{ Material(0, 0, MainBase, .125f, 0), Material(Emitter, MainBase, Quota, .125f, 2 * Ln2) };
        fixture.input.identity.views[1] = fixture.Rows<RenderRow>(gpu, materials);

        const ChainStream stream[]{ { Head, Tail, 2, 1, GenerationLo, GenerationHi, 101, 0 } };
        std::array<ChainSlot, ChainBase + Quota> slots{};
        slots[ChainBase + Head] = { GenerationLo, GenerationHi, 100, 0, Invalid, Tail, 0, 1, 0, 0, Head, Tail };
        slots[ChainBase + Tail] = { GenerationLo, GenerationHi, 101, 0, Head, Invalid, 1, 1, 2 * HalfLength, 0, Head, Tail };
        const auto mainGeneration = fixture.input.identity.particle;
        EmitterData row{};
        row.mode = { static_cast<uint32_t>(SourceKind::ParticleChain), 0, 0, colorByLength ? 1u : 0u }; // width always driven by Age
        row.ranges = { ChainBase, Quota, MainBase, Quota };
        row.render = { EndpointBase, SegmentBase, 1, Emitter };
        row.generation = { GenerationLo, GenerationHi, RibbonGenLow, RibbonGenHigh };
        row.geometry = { 1, 2, .125f, 0 };
        row.reference = { 0, 0, 1 };
        row.publication = { frame, static_cast<uint32_t>(mainGeneration), static_cast<uint32_t>(mainGeneration >> 32), PublicationFlags(Dense) };
        const auto constants = gpu.Constant(row);
        const auto output = [&](ID3D11Buffer* buffer) {
            ComPtr<ID3D11UnorderedAccessView> uav;
            ThrowIfFailed(gpu.device->CreateUnorderedAccessView(buffer, nullptr, &uav));
            return uav;
        };
        constexpr UINT ReadWrite = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
        const auto endpoints = gpu.Array<Endpoint>(std::array<Endpoint, EndpointBase + Quota>{}, ReadWrite);
        const auto segments = gpu.Array<Segment>(std::array<Segment, SegmentBase + Quota>{}, ReadWrite);
        const auto counters = gpu.Array<uint32_t>(std::array<uint32_t, 5>{}, D3D11_BIND_UNORDERED_ACCESS);
        const auto endpointsUAV = output(endpoints.Get()), segmentsUAV = output(segments.Get()), countersUAV = output(counters.Get());
        auto* endpointView = fixture.Own(gpu.View(endpoints.Get()));
        auto* segmentView = fixture.Own(gpu.View(segments.Get()));
        auto* emitterView = fixture.Rows<EmitterData>(gpu, std::array{ row });
        auto* slotView = fixture.Rows<ChainSlot>(gpu, slots);
        auto* streamView = fixture.Rows<ChainStream>(gpu, stream);
        auto* c = gpu.context.Get();
        const auto dispatch = [&](ID3D11ComputeShader* shader, std::span<ID3D11ShaderResourceView* const> inputs,
                                  std::span<ID3D11UnorderedAccessView* const> writes) {
            auto* cb = constants.Get();
            c->CSSetConstantBuffers(3, 1, &cb);
            c->CSSetShaderResources(0, static_cast<UINT>(inputs.size()), inputs.data());
            c->CSSetUnorderedAccessViews(0, static_cast<UINT>(writes.size()), writes.data(), nullptr);
            c->CSSetShader(shader, nullptr, 0);
            c->Dispatch(1, 1, 1);
            c->ClearState();
        };
        dispatch(kernels.prepare.Get(), std::array<ID3D11ShaderResourceView*, 4>{ mainView, nullptr, slotView, streamView }, std::array{ endpointsUAV.Get() });
        dispatch(kernels.segments.Get(), std::array{ endpointView }, std::array{ segmentsUAV.Get(), countersUAV.Get() });

        // Both runs must reach L4 with the same drawable GPU-prepared primitives.
        // The wrong owner is live in its slot; Prepare/Segments do not check emitterIndex.
        const auto points = ReadRibbonRows<Endpoint, EndpointBase + Quota>(gpu, endpoints.Get());
        const auto edges = ReadRibbonRows<Segment, SegmentBase + Quota>(gpu, segments.Get());
        const auto& head = points[EndpointBase + Head];
        const auto& tail = points[EndpointBase + Tail];
        const auto& edge = edges[SegmentBase + Head];
        Require(head.valid == 1 && tail.valid == 1 && head.emitterDense == Dense && tail.emitterDense == Dense &&
            head.position.x == a.position.x && tail.position.x == b.position.x && head.age == a.life && tail.age == b.life &&
            head.normalizedLength == 0.f && tail.normalizedLength == 1.f &&
            head.next == EndpointBase + Tail && tail.previous == EndpointBase + Head && tail.connected == 1 &&
            edge.endpointA == EndpointBase + Head && edge.endpointB == EndpointBase + Tail &&
            edge.subdivisionIndex == 0 && edge.subdivisionCount == 1, "production kernels must yield the mapped live ParticleChain segment");
        std::cout << std::format("PASS ParticleChain prepared endpoints {}->{} map to pool slots {}->{}; tail_emitter={}\n",
            edge.endpointA, edge.endpointB, MainBase + Head, MainBase + Tail, b.emitterIndex);

        auto draw = Packet(SurfaceKind::Ribbon, materials[Emitter], mainView);
        draw.views[6] = endpointView; draw.views[7] = segmentView; draw.views[8] = emitterView;
        draw.geometry = { Quota, 1, RibbonGenLow, RibbonGenHigh };
        draw.ribbonPublication = { row.publication.x, row.publication.y, row.publication.z, row.publication.w };
        fixture.packets.push_back(draw);
        fixture.Enable(1);
        return fixture;
    }

    GPUParticlesVolume::Metadata UniformVolume(uint32_t slot, uint32_t emitter)
    {
        GPUParticlesVolume::Metadata row{};
        XMStoreFloat4x4(&row.normalizedWorldToUVW, XMMatrixTranslation(.5f, .5f, .5f));
        row.atlasScale = { 1, 1, 1, 0 };
        row.dimensions = { 2, 2, 2, 0 };
        row.slots = { slot, 1, emitter, 0 };
        return row;
    }

    void UploadUniformVolumes(const Gpu& gpu, Fixture& fixture)
    {
        const float values[]{ 1, 1, 1, 1, 1, 1, 1, 1 };
        const D3D11_SUBRESOURCE_DATA density{ values, 2 * sizeof(float), 4 * sizeof(float) };
        D3D11_TEXTURE3D_DESC desc{};
        desc.Width = desc.Height = desc.Depth = 2;
        desc.MipLevels = 1;
        desc.Format = DXGI_FORMAT_R32_FLOAT;
        desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        ComPtr<ID3D11Texture3D> atlas;
        ThrowIfFailed(gpu.device->CreateTexture3D(&desc, &density, &atlas));
        Util::SetResourceName(atlas.Get(), "L4UniversalProbe::UnitDensity");
        auto& identity = fixture.input.identity;
        identity.views[2] = fixture.Rows<GPUParticlesVolume::Metadata>(gpu, fixture.input.metadata);
        identity.views[3] = fixture.Own(gpu.View(atlas.Get()));
        Util::SetResourceName(identity.views[3], "L4UniversalProbe::UnitDensitySRV");
        identity.metadataCount = static_cast<uint32_t>(fixture.input.metadata.size());
    }

    Fixture Volumes(const Gpu& gpu, uint32_t frame)
    {
        // Two independent volume emitters, with intact GPU rows even when the first is disabled.
        // Unit density, .25-world-unit reference length, centered at z=.25 -> [1/8,3/8].
        Fixture fixture(frame, 3, 3, Travel::Forward);
        const std::array particles{ At(World(Rays[0], .25f, Travel::Forward), 0),
            At(World(Rays[0], .25f, Travel::Forward), 1), At(World(Rays[0], PlaneDepth, Travel::Forward), 2) };
        const std::array materials{ Material(0, 0, 1, .25f, 2 * Ln2), Material(1, 1, 1, .25f, 4 * Ln2),
            Material(2, 2, 1, .5f, 2 * Ln2) };
        auto& identity = fixture.input.identity;
        identity.views[0] = fixture.Rows<Particle>(gpu, particles);
        identity.views[1] = fixture.Rows<RenderRow>(gpu, materials);
        fixture.input.metadata = { UniformVolume(0, 0), UniformVolume(1, 1) };
        UploadUniformVolumes(gpu, fixture);
        fixture.packets.push_back(Packet(SurfaceKind::Billboard, materials[2], identity.views[0]));
        return fixture;
    }

    ID3D11ShaderResourceView* OpticalAtlas(const Gpu& gpu, Fixture& fixture, float first, float second, const char* name)
    {
        const XMFLOAT4 texels[]{ { first, 0, 0, 1 }, { second, 0, 0, 1 } };
        const D3D11_SUBRESOURCE_DATA initial[]{ { texels, sizeof(XMFLOAT4), 0 }, { texels + 1, sizeof(XMFLOAT4), 0 } };
        D3D11_TEXTURE2D_DESC desc{};
        desc.Width = desc.Height = desc.MipLevels = desc.SampleDesc.Count = 1;
        desc.ArraySize = 2;
        desc.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
        desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        ComPtr<ID3D11Texture2D> atlas;
        ThrowIfFailed(gpu.device->CreateTexture2D(&desc, initial, &atlas));
        Util::SetResourceName(atlas.Get(), "L4UniversalProbe::%s", name);
        auto* view = fixture.Own(gpu.View(atlas.Get()));
        Util::SetResourceName(view, "L4UniversalProbe::%sSRV", name);
        return view;
    }

    Fixture SeparateOpticalAtlases(const Gpu& gpu, uint32_t frame)
    {
        auto fixture = Surface(gpu, frame, SurfaceKind::Mesh); // preserve real Mesh bindings for emitter 1
        auto& identity = fixture.input.identity;
        identity.slots = 5;
        identity.emitters = 3;
        std::array<Particle, 5> particles{};
        particles[0] = At(World(Rays[0], PlaneDepth, Travel::Forward), 0);
        particles[2] = At(World(Rays[0], PlaneDepth, Travel::Forward), 1);
        particles[4] = At(World(Rays[0], .25f, Travel::Forward), 2);
        std::array materials{ Material(0, 0, EmitterQuota, .5f, .04), Material(1, 2, EmitterQuota, .5f, .04),
            Material(2, 4, 1, .25f, .04) };
        materials[0].textures.z = 1;
        materials[1].textures.z = 1;  // the same slice index deliberately points to a different atlas
        materials[2].textures.z = 0;
        identity.views[0] = fixture.Rows<Particle>(gpu, particles);
        identity.views[1] = fixture.Rows<RenderRow>(gpu, materials);
        identity.views[7] = OpticalAtlas(gpu, fixture, float(2 * Ln2), float(4 * Ln2), "GlobalOpticalDepth");
        fixture.input.metadata = { UniformVolume(4, 2) };
        UploadUniformVolumes(gpu, fixture);

        auto mesh = fixture.packets[1];
        mesh.views[0] = identity.views[0];
        mesh.opticalDepthOverride = OpticalAtlas(gpu, fixture, float(10 * Ln2), float(6 * Ln2), "MeshOpticalDepth");
        // Mesh first forces a rebind of the global array for the very next Billboard draw.
        fixture.packets = { mesh, Packet(SurfaceKind::Billboard, materials[0], identity.views[0]) };
        fixture.Enable(3);
        return fixture;
    }

    template<class T, size_t N, class Get>
    void VerifySlots(const std::array<T*, N>& expected, Get get, std::string_view name)
    {
        std::array<T*, N> actual{};
        get(static_cast<UINT>(N), actual.data());
        for (auto* object : actual)
            if (object) object->Release(); // expected objects remain owned by the fixture
        for (size_t i = 0; i < N; ++i)
            Require(actual[i] == expected[i], std::format("state leaked: {} slot {}", name, i));
    }

    // Fill both touched and untouched slots. An old prefix in CS t0 must be
    // temporarily detached for UAV writes and restored just like ordinary reads.
    template<class Submit> void SentinelSubmit(const Gpu& gpu, ID3D11ShaderResourceView* prefix, Submit submit)
    {
        Require(prefix != nullptr, "state alias fixture requires an allocated prefix");
        auto* c = gpu.context.Get();
        const auto a = gpu.View(gpu.Array<XMFLOAT4>(std::array{ XMFLOAT4{ 1, 2, 3, 4 } }).Get());
        const auto b = gpu.View(gpu.Array<XMFLOAT4>(std::array{ XMFLOAT4{ 4, 3, 2, 1 } }).Get());
        std::array<ID3D11ShaderResourceView*, 16> vs{};
        std::array<ID3D11ShaderResourceView*, 24> ps{};
        for (size_t i = 0; i < vs.size(); ++i) vs[i] = (i % 2 ? a : b).Get();
        for (size_t i = 0; i < ps.size(); ++i) ps[i] = (i % 2 ? b : a).Get();
        const std::array cs{ prefix };
        c->VSSetShaderResources(0, static_cast<UINT>(vs.size()), vs.data());
        c->PSSetShaderResources(0, static_cast<UINT>(ps.size()), ps.data());
        c->CSSetShaderResources(0, static_cast<UINT>(cs.size()), cs.data());
        const auto cbA = gpu.Constant(Constants{});
        const auto cbB = gpu.Constant(Constants{});
        const std::array buffers{ cbA.Get(), cbB.Get(), cbB.Get(), cbA.Get(), cbB.Get() };
        const auto count = static_cast<UINT>(buffers.size());
        c->VSSetConstantBuffers(0, count, buffers.data());
        c->GSSetConstantBuffers(0, count, buffers.data());
        c->PSSetConstantBuffers(0, count, buffers.data());
        c->CSSetConstantBuffers(0, count, buffers.data());
        D3D11_SAMPLER_DESC sampler{};
        sampler.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT;
        sampler.AddressU = sampler.AddressV = sampler.AddressW = D3D11_TEXTURE_ADDRESS_MIRROR;
        sampler.MaxLOD = D3D11_FLOAT32_MAX;
        ComPtr<ID3D11SamplerState> samplerA, samplerB;
        ThrowIfFailed(gpu.device->CreateSamplerState(&sampler, &samplerA));
        sampler.AddressU = D3D11_TEXTURE_ADDRESS_BORDER;
        ThrowIfFailed(gpu.device->CreateSamplerState(&sampler, &samplerB));
        const std::array samplers{ samplerA.Get(), samplerB.Get() };
        c->PSSetSamplers(1, static_cast<UINT>(samplers.size()), samplers.data());
        const D3D11_VIEWPORT expectedViewport{ 7, 11, 13, 19, .25f, .75f };
        c->RSSetViewports(1, &expectedViewport);
        c->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_LINESTRIP);
        c->CSSetShader(gpu.query.Get(), nullptr, 0);

        submit();

        VerifySlots(vs, [&](UINT n, auto** p) { c->VSGetShaderResources(0, n, p); }, "VS SRV");
        VerifySlots(ps, [&](UINT n, auto** p) { c->PSGetShaderResources(0, n, p); }, "PS SRV");
        VerifySlots(cs, [&](UINT n, auto** p) { c->CSGetShaderResources(0, n, p); }, "CS SRV");
        VerifySlots(buffers, [&](UINT n, auto** p) { c->VSGetConstantBuffers(0, n, p); }, "VS CB");
        VerifySlots(buffers, [&](UINT n, auto** p) { c->GSGetConstantBuffers(0, n, p); }, "GS CB");
        VerifySlots(buffers, [&](UINT n, auto** p) { c->PSGetConstantBuffers(0, n, p); }, "PS CB");
        VerifySlots(buffers, [&](UINT n, auto** p) { c->CSGetConstantBuffers(0, n, p); }, "CS CB");
        VerifySlots(samplers, [&](UINT n, auto** p) { c->PSGetSamplers(1, n, p); }, "PS samplers starting at 1");
        D3D11_VIEWPORT viewport{};
        UINT viewports = 1;
        c->RSGetViewports(&viewports, &viewport);
        Require(viewports == 1 && std::memcmp(&expectedViewport, &viewport, sizeof(viewport)) == 0, "state leaked: viewport");
        D3D11_PRIMITIVE_TOPOLOGY topology{};
        c->IAGetPrimitiveTopology(&topology);
        Require(topology == D3D11_PRIMITIVE_TOPOLOGY_LINESTRIP, "state leaked: IA topology");
        ComPtr<ID3D11ComputeShader> shader;
        c->CSGetShader(&shader, nullptr, nullptr);
        Require(shader.Get() == gpu.query.Get(), "state leaked: CS shader");
        c->ClearState();
    }

    // Verify all raw prefix layers at three texel-center rays and the real query
    // at world-space receivers. In particular, T must not start falling in the
    // layer containing the sheet: the ceil endpoint starts the one-bin ramp.
    std::vector<float> Verify(const Gpu& gpu, Field field, std::string_view label, Travel travel,
        double surfaceTau, double volumeTau = 0, double sideTau = 0, float depth = PlaneDepth)
    {
        const bool reverse = travel == Travel::Reverse;
        const double sheet = reverse ? 1. - depth : depth;
        const double bin = std::ceil(sheet * Shape.layers);
        const auto raw = gpu.Read(field);
        auto opticalDepth = [&](size_t ray, double s) {
            const double surface = ray == 0 ? surfaceTau : ray == 1 ? sideTau : 0.;
            const double medium = ray == 0 ? volumeTau : 0.;
            return surface * std::clamp(s * Shape.layers - bin, 0., 1.) + medium * std::clamp(4. * (s - .125), 0., 1.);
        };
        for (UINT slice = 0; slice < raw.size(); ++slice) {
            const double end = (1. + (slice % Shape.layers)) / Shape.layers;
            for (size_t ray = 0; ray < Rays.size(); ++ray) {
                const double expected = opticalDepth(ray, end);
                const double got = raw[slice][ray];
                Require(std::isfinite(got) && std::abs(got - expected) <= 3e-5 * std::max(1., expected),
                    std::format("{} raw tau cascade={} layer={} ray={}: got {:.10g}, expected {:.10g}",
                        label, slice / Shape.layers, slice % Shape.layers, ray, got, expected));
            }
        }
        const std::array depths{ 0., std::max(0., sheet - .01), sheet, bin / Shape.layers,
            std::min(1., (bin + .5) / Shape.layers), std::min(1., (bin + 1.) / Shape.layers), 1. };
        std::vector<Receiver> receivers;
        for (uint32_t c = 0; c < 2; ++c)
            for (const auto ray : Rays)
                for (const double s : depths) receivers.push_back({ World(ray, static_cast<float>(reverse ? 1. - s : s), travel), c });
        const auto sampled = gpu.Sample(field, receivers);
        for (size_t i = 0; i < sampled.size(); ++i) {
            const size_t ray = (i / depths.size()) % Rays.size(), sample = i % depths.size();
            const double expected = std::exp(-std::min(80., opticalDepth(ray, depths[sample])));
            const double got = sampled[i];
            // Relative error still requires nonzero T at high finite optical depths.
            Require(std::isfinite(got) && std::abs(got - expected) <= 1e-4 * expected,
                std::format("{} T cascade={} ray={} travel={:.8g}: got {:.10g}, expected {:.10g}",
                    label, receivers[i].cascade, ray, depths[sample], got, expected));
        }
        std::cout << std::format("PASS {:27} main={} caster_bin={} raw_back={:.8g} T_source={:.8g} T_before_sheet={:.8g} T_back={:.8g} T_side_back={:.8g}\n",
            label, field.identity.views[0] != nullptr, bin, raw[Shape.layers - 1][0], sampled[0], sampled[1],
            sampled[depths.size() - 1], sampled[2 * depths.size() - 1]);
        return sampled;
    }

    void VerifyChainFootprint(const Gpu& gpu, Field field, bool wrongOwner, bool colorByLength = false)
    {
        // The two endpoint ages produce alpha 25/32 and 7/32. Interior rays at
        // t=.1/.9 must interpolate different alpha, while the midpoint stays .5.
        // Half widths 3/16 and 1/32 at those endpoints yield .171875 and
        // .046875 on the rays, so the V+1/8 probe is inside only on the left.
        constexpr float Left = CenterU - 2.f / 16, Right = CenterU + 2.f / 16, Offset = 1.f / 8;
        constexpr std::array rays{ Ray{ Left, CenterV }, Ray{ Left, CenterV + Offset },
            Ray{ Right, CenterV }, Ray{ Right, CenterV + Offset } };
        constexpr std::array alpha{ .725, .725, .275, 0. };
        std::vector<Receiver> receivers;
        for (uint32_t cascade = 0; cascade < 2; ++cascade)
            for (const auto ray : rays) receivers.push_back({ World(ray, 1, Travel::Forward), cascade });
        const auto t = gpu.Sample(field, receivers);
        for (size_t i = 0; i < t.size(); ++i) {
            const double expected = wrongOwner ? 1. : std::exp(-2 * Ln2 * alpha[i % rays.size()]);
            Require(std::abs(t[i] - expected) < 1e-4,
                std::format("ParticleChain ColorDriver={} wrong_owner={} cascade={} footprint ray {} T={:.8g}, expected {:.8g}",
                    colorByLength ? "Length" : "Age", wrongOwner, receivers[i].cascade, i % rays.size(), t[i], expected));
        }
        std::cout << std::format("PASS ParticleChain ColorDriver={} wrong_owner={} footprint T left(center/wide)={:.8g}/{:.8g} right(center/wide)={:.8g}/{:.8g}\n",
            colorByLength ? "Length" : "Age", wrongOwner, t[0], t[1], t[2], t[3]);
    }

    void VerifyCrossVSFailure(const Gpu& gpu, Producer& producer)
    {
        auto fixture = Surface(gpu, 201, SurfaceKind::Cross);
        auto& billboard = fixture.packets[1];
        billboard.kind = SurfaceKind::Billboard;
        billboard.views[4] = billboard.views[5] = nullptr;
        billboard.geometry = {};
        billboard.constants.control.z = EmitterQuota;
        auto run = [&](uint32_t mask, std::string_view label) {
            fixture.Enable(mask);
            const auto& input = fixture.input;
            const bool accepted = producer.Produce(gpu.device.Get(), gpu.context.Get(), input, Shape, [] { return true; });
            Require(accepted, std::format("{}: {}", label, producer.Reason()));
            const auto field = producer.Query(input.identity, input.light);
            Require(bool(field), "variant failure must not revoke a valid Billboard field");
            return Verify(gpu, field, label, Travel::Forward, Ln2, 0, Ln2);
        };
        // Both variants start cold. The private input shader directory intentionally
        // fails only Cross; the valid Billboard packet follows it and must still compile.
        const auto failedCross = run(3, "VS-failure/cold-cross-before-cold-billboard");
        Require(run(2, "VS-failure/good-only") == failedCross, "failed Cross VS changed good surface T");
        Require(run(3, "VS-failure/latched-cross") == failedCross, "latched Cross failure changed good surface T");
        gpu.CheckDebug();
        std::cout << "L4_UNIVERSAL_CROSS_VS_FAILURE=PASS\n";
    }
}

int main(int argc, char** argv) try
{
    Gpu gpu;
    Producer producer;
    if (argc != 1) {
        Require(argc == 2 && std::string_view(argv[1]) == "--cross-vs-failure", "unexpected probe arguments");
        VerifyCrossVSFailure(gpu, producer);
        return 0;
    }
    uint32_t frame = 100;
    uint32_t numericCases = 0;
    ComPtr<ID3D11ShaderResourceView> prefixAlias;
    constexpr std::array shapes{ SurfaceKind::Billboard, SurfaceKind::Cross, SurfaceKind::Ribbon, SurfaceKind::Mesh };
    constexpr std::array names{ "Billboard", "Cross", "SourceHistory-no-main", "Mesh-transparent" };
    auto run = [&](const Fixture& fixture, std::string_view label, double tau, double volume = 0,
                   SurfaceOptions options = {}, bool withSentinels = false, std::optional<double> sideTau = {}) {
        const auto& input = fixture.input;
        const auto submit = [&] {
            const bool produced = producer.Produce(gpu.device.Get(), gpu.context.Get(), input, Shape, [] { return true; });
            Require(produced, std::format("{}: Producer::Produce refused valid input: {}", label, producer.Reason()));
        };
        if (withSentinels) {
            SentinelSubmit(gpu, prefixAlias.Get(), submit);
            std::cout << "PASS inherited binding sentinels: " << label << '\n';
        } else submit();
        const auto field = producer.Query(input.identity, input.light);
        Require(bool(field), std::format("{}: no current prefix publication", label));
        if (!prefixAlias) prefixAlias = field.prefix; // intentionally retain the existing resource as an alias sentinel
        Require(producer.AllocatedBytes() == Shape.Bytes() && Shape.Bytes() <= BudgetBytes, "production texture pair budget");
        const auto allocated = producer.AllocatedConfiguration();
        Require(allocated && *allocated == Shape, "actual cached allocation shape");
        Require(field.constants.sourceDepth.x == (options.travel == Travel::Reverse ? 1.f : 0.f) &&
            field.constants.sourceDepth.y == field.constants.sourceDepth.x, "published source depth orientation");
        const bool wide = !fixture.input.surfaces.empty() && fixture.input.surfaces[0].kind == SurfaceKind::Billboard;
        auto sampled = Verify(gpu, field, label, options.travel, tau, volume, sideTau.value_or(wide ? tau : 0.), options.depth);
        ++numericCases;
        return sampled;
    };
    for (size_t i = 0; i < shapes.size(); ++i) {
        const std::string name = names[i];
        const auto kind = shapes[i];
        auto plain = Surface(gpu, ++frame, kind);
        run(plain, name + "/on-e1", Ln2, 0, {}, i != 0);
        plain.Enable(3);
        run(plain, name + "/both-on-overlap", 3 * Ln2);
        plain.Enable(1);
        run(plain, name + "/off-e1-on-e0", 2 * Ln2);
        SurfaceOptions options{ .travel = Travel::Reverse };
        run(Surface(gpu, ++frame, kind, options), name + "/reverse-travel", Ln2, 0, options);
        run(Surface(gpu, ++frame, kind, { .dead = true }), name + "/dead", 0);
        run(Surface(gpu, ++frame, kind, { .repeat = true }), name + "/repeat-in-one-draw", 2 * Ln2);
        if (kind != SurfaceKind::Billboard)
            run(Surface(gpu, ++frame, kind, { .stale = true }), name + "/stale-aux", 0);
    }
    SurfaceOptions side{ .travel = Travel::Side };
    run(Surface(gpu, ++frame, SurfaceKind::Billboard, side), "Billboard/side-light-axis", Ln2, 0, side);
    SurfaceOptions end{ .depth = 251.f / 256 };
    run(Surface(gpu, ++frame, SurfaceKind::Billboard, end), "Billboard/beyond-last-bin", 0, 0, end);
    run(Surface(gpu, ++frame, SurfaceKind::Ribbon, { .tiled = true }), "SourceHistory/wrapped-atlas", 2 * Ln2);

    // Opaque casters now belong to native sun depth. An old L4 packet is invalid,
    // even with otherwise live overlapping geometry and the valid WrapU flag.
    auto meshPackets = Surface(gpu, ++frame, SurfaceKind::Mesh);
    const auto transparentOnly = run(meshPackets, "Mesh/legacy-bit-good-only", Ln2);
    auto invalidMesh = meshPackets.packets[0];
    invalidMesh.constants.control.y = RetiredOpaqueBit;
    const auto skippedLegacyPacket = [&] {
        return std::string_view(producer.Reason()) == "surface packet skipped: invalid controls or material SRV";
    };
    auto& surfaces = meshPackets.input.surfaces;
    surfaces.insert(surfaces.begin(), invalidMesh);
    Require(run(meshPackets, "Mesh/legacy-bit-before-good", Ln2) == transparentOnly && skippedLegacyPacket(),
        "legacy opaque bit must be rejected without changing the healthy Mesh field");
    std::reverse(surfaces.begin(), surfaces.end());
    surfaces.back().constants.control.y |= WrapFlag;
    Require(run(meshPackets, "Mesh/legacy-plus-wrap-after-good", Ln2) == transparentOnly && skippedLegacyPacket(),
        "WrapU must not allow the legacy opaque bit through validation");
    surfaces = { invalidMesh };
    const auto& legacyInput = meshPackets.input;
    Require(!producer.Produce(gpu.device.Get(), gpu.context.Get(), legacyInput, Shape, [] { return true; }) &&
        !producer.Query(legacyInput.identity, legacyInput.light) && skippedLegacyPacket(),
        "legacy opaque-only input must not publish or expose a stale L4 field");
    std::cout << "PASS Mesh/legacy-bit-only: no L4 field published\n";

    auto volume = Volumes(gpu, ++frame);
    volume.Enable(0);
    run(volume, "Volume/only", 0, 3 * Ln2);
    volume.Enable(1);
    const auto mixedHealthy = run(volume, "Mixed/all-on", Ln2, 3 * Ln2);
    volume.input.disabledVolumeEmitters = { 0 };
    run(volume, "Mixed/first-volume-off", Ln2, 2 * Ln2);
    volume.input.disabledVolumeEmitters = { 0, 1 };
    run(volume, "Mixed/all-volume-off", Ln2);

    // The previous mixed malformed-packet case now requires local rejection:
    // preserve the good Billboard as well as the correctly accumulated Volume.
    volume.input.disabledVolumeEmitters.clear();
    auto invalid = volume.input.surfaces.front();
    invalid.views[0] = nullptr;
    volume.input.surfaces.push_back(invalid);
    Require(run(volume, "Mixed/invalid-packet-keeps-good", Ln2, 3 * Ln2) == mixedHealthy,
        "invalid packet changed a valid mixed field");

    auto sheets = Surface(gpu, ++frame, SurfaceKind::Billboard);
    const auto healthy = run(sheets, "Isolate/good-only", Ln2);
    auto bad = sheets.packets[0];
    bad.views[0] = nullptr;
    sheets.input.surfaces.insert(sheets.input.surfaces.begin(), bad);
    Require(run(sheets, "Isolate/bad-before-good", Ln2) == healthy, "bad first packet changed good surface T");
    std::reverse(sheets.input.surfaces.begin(), sheets.input.surfaces.end());
    Require(run(sheets, "Isolate/bad-after-good", Ln2) == healthy, "bad last packet changed good surface T");

    auto atlases = SeparateOpticalAtlases(gpu, ++frame);
    atlases.input.disabledVolumeEmitters = { 2 };
    atlases.Enable(1);
    run(atlases, "Atlas/mesh-local-only", 3 * Ln2);
    atlases.Enable(2);
    run(atlases, "Atlas/billboard-global-only", 2 * Ln2);
    atlases.input.disabledVolumeEmitters.clear();
    atlases.Enable(3);
    const auto atlasMixed = run(atlases, "Atlas/mesh-then-billboard", 5 * Ln2, Ln2, {}, true, 2 * Ln2);
    std::reverse(atlases.input.surfaces.begin(), atlases.input.surfaces.end());
    Require(run(atlases, "Atlas/billboard-then-mesh", 5 * Ln2, Ln2, {}, false, 2 * Ln2) == atlasMixed,
        "Mesh t22 override changed mixed T when draw order was reversed");
    atlases.Enable(0);
    run(atlases, "Atlas/volume-global-only", 0, Ln2);

    const RibbonChainKernels chainKernels;
    for (const bool wrongOwner : { false, true }) {
        const auto chain = ParticleChain(gpu, chainKernels, ++frame, wrongOwner);
        run(chain, wrongOwner ? "ParticleChain/wrong-slot-owner" : "ParticleChain/live-slot-mapping", wrongOwner ? 0. : Ln2);
        VerifyChainFootprint(gpu, producer.Query(chain.input.identity, chain.input.light), wrongOwner);
    }
    // t=.5 is identical for both alpha conventions; the two off-center rays
    // distinguish life-driven extinction from a length-driven display curve.
    const auto chainByLength = ParticleChain(gpu, chainKernels, ++frame, false, true);
    run(chainByLength, "ParticleChain/length-display-age-shadow", Ln2);
    VerifyChainFootprint(gpu, producer.Query(chainByLength.input.identity, chainByLength.input.light), false, true);

    auto ribbon = Surface(gpu, ++frame, SurfaceKind::Ribbon);
    const auto& input = ribbon.input;
    const auto produce = [&](auto current) { return producer.Produce(gpu.device.Get(), gpu.context.Get(), input, Shape, current); };
    unsigned checkpoints = 0;
    Require(produce([&] { ++checkpoints; return true; }) && checkpoints > 1 && bool(producer.Query(input.identity, input.light)),
        "surface publication requires at least one revalidation");
    unsigned attempted = 0;
    SentinelSubmit(gpu, prefixAlias.Get(), [&] {
        Require(!produce([&] { return ++attempted < checkpoints; }) && attempted == checkpoints &&
                !producer.Query(input.identity, input.light), "late input change must revoke the field, not expose a stale or partial result");
    });
    std::cout << "PASS late input invalidation and binding restoration: " << producer.Reason() << '\n';

    Require(Configuration{}.Bytes() == 32ull * 1024 * 1024 && Configuration{ 257, 256, 32 }.Bytes() == 0,
        "checked 32 MiB default and over-budget rejection");
    gpu.CheckDebug();
    std::cout << "L4_UNIVERSAL_NUMERIC_CASES=" << numericCases << "\nL4_UNIVERSAL_WARP=PASS\n";
    return 0;
}
catch (const std::exception& error)
{
    std::cout << "FAIL: " << error.what() << '\n';
    return 1;
}
