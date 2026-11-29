#define NOMINMAX
#include <d3d11.h>
#include <d3dcompiler.h>
#include <wrl/client.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <string>
#include <vector>
#include "GPUParticlesSceneMotion.h"
using Microsoft::WRL::ComPtr;

struct float3 { float x, y, z; };
using float4x4 = std::array<float, 16>;
using F = std::array<float, 4>;
using U = std::array<uint32_t, 4>;

// Engine-free shell for the actual compiled accessor and invalidation/bind bodies.
namespace globals
{
    struct State { uint32_t frameCount = 17; } engineState, *state = &engineState;
    namespace game
    {
        struct Camera {
            float4x4 projection{};
            float3 eye{};
            const auto& GetCameraViewProjUnjittered() const { return projection; }
            const auto& GetCameraPosAdjust() const { return eye; }
        } frameBufferCached;
    }
    namespace d3d { ID3D11Device* device = nullptr; ID3D11DeviceContext* context = nullptr; }
}
struct ExponentialHeightFog
{
    bool loaded = true, volumetricShadersFailed = false, hasIntegratedLightScattering = true;
    uint32_t integratedLightScatteringFrame = 17;
    struct Settings {
        bool enabled = true, volumetricFogEnabled = true;
        float volumetricFogExtinctionScale = 1, fogDensity = 8, volumetricFogDistance = 280, volumetricFogStartDistance = 24;
    } settings;
    struct Texture { struct { ID3D11ShaderResourceView* value; auto* get() const { return value; } } srv; };
    Texture* integratedLightScattering = nullptr;
    struct {
        float4x4 unjitteredViewProjection{};
        float3 eye{};
        ID3D11Buffer* frameBuffer = nullptr;
        ID3D11Device* device = nullptr;
        ID3D11DeviceContext* context = nullptr;
    } integratedLightScatteringView;
    struct { bool valid = false; } pendingSceneDepthHistory;
    void BindIntegratedLightScatteringForMainView(ID3D11DeviceContext*, ID3D11Buffer*, const float3&) noexcept;
    void InvalidateIntegratedLightScattering();
    void BindIntegratedLightScattering();
};
#include "fog_accessor.inc"

struct Render { F size[4], color[4], position, soft; U slots; F uv, light, base, emission, material; U textures; };
struct Particle { F positionLife, velocityMaxLife, sizeColor; U indices; };
struct Metadata { float4x4 transform; F atlasOffset, atlasScale, dimensions; U slots; };
struct VolumeFrame { float4x4 inverse; F eye, viewport, depthRange; U control; };
struct Mesh { F base, emission, parameters, normal; U textures0, textures1, channelsFlags; };
struct Fragment { F world, eye; U flags; F velocity; };
static_assert(sizeof(Render) == 272 && sizeof(Particle) == 64 && sizeof(Metadata) == 128 && sizeof(VolumeFrame) == 128 && sizeof(Mesh) == 112);

int checks = 0, failures = 0;
void Check(bool pass, const std::string& name)
{
    ++checks;
    if (!pass) { ++failures; std::printf("FAIL %s\n", name.c_str()); }
}
void Require(HRESULT code, const char* what)
{
    if (FAILED(code)) { std::printf("HRESULT=%08x %s\n", unsigned(code), what); throw std::runtime_error(what); }
}
void Expect(F actual, F expected, const std::string& name)
{
    for (unsigned i = 0; i < 4; ++i) {
        bool pass = std::isfinite(actual[i]) && std::abs(actual[i] - expected[i]) < 3e-5f;
        Check(pass, name + " channel=" + std::to_string(i));
        if (!pass) std::printf("  actual=%g expected=%g\n", double(actual[i]), double(expected[i]));
    }
}
std::vector<char> Load(const std::string& name)
{
    std::ifstream source(name + ".bin", std::ios::binary);
    std::vector<char> code((std::istreambuf_iterator<char>(source)), {});
    if (code.empty()) throw std::runtime_error("Missing shader: " + name);
    return code;
}
enum class Surface { Mesh, MeshRibbon, Sprite, SpriteRibbon };
struct Pixel
{
    ComPtr<ID3D11PixelShader> shader;
    ComPtr<ID3D11ShaderReflection> reflection;
    Surface surface;
    Pixel(ID3D11Device* device, const std::string& name, Surface kind = Surface::Mesh) : surface(kind)
    {
        const auto code = Load(name);
        Require(device->CreatePixelShader(code.data(), code.size(), nullptr, &shader), "create PS");
        Require(D3DReflect(code.data(), code.size(), IID_PPV_ARGS(&reflection)), "reflect PS");
    }
    bool Uses(const char* name, UINT slot, D3D_SHADER_INPUT_TYPE type) const
    {
        D3D11_SHADER_INPUT_BIND_DESC desc{};
        return SUCCEEDED(reflection->GetResourceBindingDescByName(name, &desc)) && desc.BindPoint == slot && desc.Type == type;
    }
    UINT Offset(const char* name, const char* member = nullptr) const
    {
        D3D11_SHADER_DESC description{};
        Require(reflection->GetDesc(&description), "reflect fields");
        for (UINT i = 0; i < description.ConstantBuffers; ++i) {
            auto* cb = reflection->GetConstantBufferByIndex(i);
            D3D11_SHADER_BUFFER_DESC buffer{};
            Require(cb->GetDesc(&buffer), "reflect buffer");
            for (UINT j = 0; j < buffer.Variables; ++j) {
                auto* v = cb->GetVariableByIndex(j);
                D3D11_SHADER_VARIABLE_DESC variable{};
                Require(v->GetDesc(&variable), "reflect variable");
                if (std::string(variable.Name).find(name) == std::string::npos) continue;
                if (!member) return variable.StartOffset;
                D3D11_SHADER_TYPE_DESC field{};
                Require(v->GetType()->GetMemberTypeByName(member)->GetDesc(&field), "reflect member");
                return variable.StartOffset + field.Offset;
            }
        }
        throw std::runtime_error(std::string("missing cbuffer field: ") + name);
    }
};
struct Gpu
{
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    ComPtr<ID3D11Texture2D> target, motionTarget, readback;
    ComPtr<ID3D11RenderTargetView> rtv, motionRTV;
    ComPtr<ID3D11BlendState> over, add, overMotion, addMotion;
    ComPtr<ID3D11SamplerState> clamp;
    ComPtr<ID3D11VertexShader> meshVS, meshRibbonVS, spriteVS, spriteRibbonVS, volumeVS;
    Gpu()
    {
        Require(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &device, nullptr, &context), "D3D11 WARP");
        auto vertex = [&](const char* name, auto& out) {
            const auto code = Load(name);
            Require(device->CreateVertexShader(code.data(), code.size(), nullptr, &out), "create VS");
        };
        vertex("surface-vs", meshVS);
        vertex("surface-ribbon-vs", meshRibbonVS);
        vertex("sprite-vs", spriteVS);
        vertex("sprite-ribbon-vs", spriteRibbonVS);
        vertex("volume-vs", volumeVS);
        D3D11_TEXTURE2D_DESC td{};
        td.Width = td.Height = td.MipLevels = td.ArraySize = td.SampleDesc.Count = 1;
        td.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
        td.BindFlags = D3D11_BIND_RENDER_TARGET;
        Require(device->CreateTexture2D(&td, nullptr, &target), "color target");
        Require(device->CreateRenderTargetView(target.Get(), nullptr, &rtv), "color RTV");
        Require(device->CreateTexture2D(&td, nullptr, &motionTarget), "motion target");
        Require(device->CreateRenderTargetView(motionTarget.Get(), nullptr, &motionRTV), "motion RTV");
        td.Usage = D3D11_USAGE_STAGING;
        td.BindFlags = 0;
        td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        Require(device->CreateTexture2D(&td, nullptr, &readback), "color staging");
        D3D11_VIEWPORT viewport{0, 0, 1, 1, 0, 1};
        context->RSSetViewports(1, &viewport);
        D3D11_RASTERIZER_DESC raster{};
        raster.CullMode = D3D11_CULL_NONE;
        raster.FillMode = D3D11_FILL_SOLID;
        raster.DepthClipEnable = TRUE;
        ComPtr<ID3D11RasterizerState> rs;
        Require(device->CreateRasterizerState(&raster, &rs), "raster");
        context->RSSetState(rs.Get());
        context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        D3D11_BLEND_DESC blend{};
        auto& color = blend.RenderTarget[0];
        color.BlendEnable = TRUE;
        color.SrcBlend = color.SrcBlendAlpha = D3D11_BLEND_ONE;
        color.DestBlend = color.DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA;
        color.BlendOp = color.BlendOpAlpha = D3D11_BLEND_OP_ADD;
        color.RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
        Require(device->CreateBlendState(&blend, &over), "premult blend");
        auto motionBlend = GPUParticlesSceneMotion::WithMotionBlend(blend);
        Require(device->CreateBlendState(&motionBlend, &overMotion), "premult motion blend");
        color.DestBlend = color.DestBlendAlpha = D3D11_BLEND_ONE;
        Require(device->CreateBlendState(&blend, &add), "add blend");
        motionBlend = GPUParticlesSceneMotion::WithMotionBlend(blend);
        Require(device->CreateBlendState(&motionBlend, &addMotion), "additive motion blend");
        D3D11_SAMPLER_DESC sampler{};
        sampler.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
        sampler.AddressU = sampler.AddressV = sampler.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
        sampler.MaxLOD = D3D11_FLOAT32_MAX;
        Require(device->CreateSamplerState(&sampler, &clamp), "linear clamp");
        auto* s = clamp.Get();
        context->PSSetSamplers(1, 1, &s); // s0 intentionally unbound
    }
    ComPtr<ID3D11Buffer> Buffer(const void* data, UINT bytes, UINT stride = 0)
    {
        D3D11_BUFFER_DESC desc{};
        desc.ByteWidth = bytes;
        desc.BindFlags = stride ? D3D11_BIND_SHADER_RESOURCE : D3D11_BIND_CONSTANT_BUFFER;
        desc.StructureByteStride = stride;
        desc.MiscFlags = stride ? D3D11_RESOURCE_MISC_BUFFER_STRUCTURED : 0;
        ComPtr<ID3D11Buffer> buffer;
        D3D11_SUBRESOURCE_DATA init{data, 0, 0};
        Require(device->CreateBuffer(&desc, &init, &buffer), "buffer");
        return buffer;
    }
    template<class T> void Structured(UINT slot, const T& value)
    {
        auto buffer = Buffer(&value, sizeof(T), sizeof(T));
        ComPtr<ID3D11ShaderResourceView> view;
        Require(device->CreateShaderResourceView(buffer.Get(), nullptr, &view), "structured SRV");
        View(slot, view.Get());
    }
    ComPtr<ID3D11ShaderResourceView> Texture(UINT width, UINT height, UINT depth, DXGI_FORMAT format, UINT stride, const void* data)
    {
        D3D11_TEXTURE3D_DESC desc{};
        desc.Width = width; desc.Height = height; desc.Depth = depth; desc.MipLevels = 1;
        desc.Format = format; desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        D3D11_SUBRESOURCE_DATA init{data, width * stride, width * height * stride};
        ComPtr<ID3D11Texture3D> texture;
        Require(device->CreateTexture3D(&desc, &init, &texture), "3D texture");
        ComPtr<ID3D11ShaderResourceView> view;
        Require(device->CreateShaderResourceView(texture.Get(), nullptr, &view), "3D texture SRV");
        return view;
    }
    void View(UINT slot, ID3D11ShaderResourceView* view) { context->PSSetShaderResources(slot, 1, &view); }
    void CB(UINT slot, ID3D11Buffer* value) { context->PSSetConstantBuffers(slot, 1, &value); }
    F ReadPixel(ID3D11Texture2D* source)
    {
        context->CopyResource(readback.Get(), source);
        D3D11_MAPPED_SUBRESOURCE mapped{};
        Require(context->Map(readback.Get(), 0, D3D11_MAP_READ, 0, &mapped), "readback");
        F result{};
        std::memcpy(result.data(), mapped.pData, sizeof(result));
        context->Unmap(readback.Get(), 0);
        return result;
    }
    F Draw(const Pixel& pixel, bool volume = false, ID3D11BlendState* blend = nullptr, F background = {}, F* motion = nullptr)
    {
        ID3D11RenderTargetView* views[]{rtv.Get(), motionRTV.Get()};
        context->OMSetRenderTargets(motion ? 2u : 1u, views, nullptr);
        context->OMSetBlendState(blend, nullptr, ~0u);
        context->ClearRenderTargetView(views[0], background.data());
        if (motion) context->ClearRenderTargetView(views[1], motion->data());
        auto* surfaceVertex = meshVS.Get();
        switch (pixel.surface) {
        case Surface::Mesh: break;
        case Surface::MeshRibbon: surfaceVertex = meshRibbonVS.Get(); break;
        case Surface::Sprite: surfaceVertex = spriteVS.Get(); break;
        case Surface::SpriteRibbon: surfaceVertex = spriteRibbonVS.Get(); break;
        }
        context->VSSetShader(volume ? volumeVS.Get() : surfaceVertex, nullptr, 0);
        context->PSSetShader(pixel.shader.Get(), nullptr, 0);
        context->Draw(3, 0);
        context->OMSetRenderTargets(0, nullptr, nullptr);
        if (motion) *motion = ReadPixel(motionTarget.Get());
        return ReadPixel(target.Get());
    }
};

constexpr F CameraData{512, 2, 510, 1024};
constexpr F Eye{10000, -4096, 256, 0};
constexpr float3 Eye3{Eye[0], Eye[1], Eye[2]};
constexpr float4x4 Projection{2,0,0,0, 0,2,0,0, 0,0,512.f/510,-1024.f/510, 0,0,1,0};
constexpr float4x4 Inverse{.5f,0,0,0, 0,.5f,0,0, 0,0,0,-510.f/1024, 0,0,1,.5f};
constexpr F Base{.61f,.33f,.16f,.52f};
constexpr F Emission{.17f,.03f,.105f,0};
constexpr F Background{.82f,.40f,.29f,.68f};
constexpr U NoTexture{~0u,~0u,~0u,~0u};
constexpr float OpticalDepth = .9f, Density = .8f;
constexpr UINT Slices = 16;
constexpr unsigned AlphaOnce = 1 << 15, BypassFog = 1 << 11, FogStageLocal = (2 << 17) | (3 << 19);

// Independent oracle: actual b12 projects w=z, U=.5+x/z. Trilinear interpolation
// of a linear ramp reduces to its clamped continuous texel index in X and Z.
float Analytical(float distance) { return std::exp2(-.008f * std::log(2.f) * distance); }
float Volumetric(float x, float z)
{
    if (z <= 24) return 1;
    constexpr float nearWithOffset = 33.5f, fogEnd = 280;
    constexpr float offset = (fogEnd - nearWithOffset * 16) / (fogEnd - nearWithOffset);
    constexpr float scale = (1 - offset) / nearWithOffset;
    const float slice = std::clamp(std::log2(std::max(z * scale + offset, 1e-6f)) * 4 - .5f, 0.f, 15.f);
    const float column = std::clamp(2 * (.5f + x / z) - .5f, 0.f, 1.f);
    return (.86f - .04f * slice - .13f * column) * Analytical(std::hypot(x, z) * std::max(0.f, 1 - fogEnd / z));
}
F Premult(float t)
{
    const float alpha = Base[3] * t;
    return { (Base[0]+Emission[0])*alpha, (Base[1]+Emission[1])*alpha, (Base[2]+Emission[2])*alpha, alpha };
}
F Blend(F source, bool add)
{
    F result{};
    for (unsigned i = 0; i < 4; ++i) result[i] = source[i] + Background[i] * (add ? 1 : (1 - source[3]));
    return result;
}
F Integrate(bool enabled, bool volume, float* visibleDepth = nullptr)
{
    // The 128-world-unit slab occupies [64,192]; 2 Z voxels -> four original steps.
    float cumulativeTransmission = 1, coveredDepth = 0;
    for (float z : {80.f,112.f,144.f,176.f}) {
        const float fog = enabled ? (volume ? Volumetric(0, z) : Analytical(z)) : 1;
        const float next = cumulativeTransmission * std::exp(-OpticalDepth * Density * Base[3] * fog * .25f);
        coveredDepth += (cumulativeTransmission - next) * z;
        cumulativeTransmission = next;
    }
    const float alpha = 1 - cumulativeTransmission;
    if (visibleDepth) *visibleDepth = alpha > 0 ? coveredDepth / alpha : 0;
    return { (Base[0]+Emission[0]/OpticalDepth)*alpha, (Base[1]+Emission[1]/OpticalDepth)*alpha,
        (Base[2]+Emission[2]/OpticalDepth)*alpha, alpha };
}

int main(int argc, char** argv)
try {
    Gpu gpu;
    Pixel sprite(gpu.device.Get(), "sprite-scene", Surface::Sprite), oldSprite(gpu.device.Get(), "sprite", Surface::Sprite);
    Pixel ribbon(gpu.device.Get(), "ribbon-scene", Surface::SpriteRibbon), mesh(gpu.device.Get(), "mesh-scene"), mixed(gpu.device.Get(), "mesh-ribbon-lit-scene", Surface::MeshRibbon);
    Pixel volume(gpu.device.Get(), "volume-scene"), oldVolume(gpu.device.Get(), "volume"), opaque(gpu.device.Get(), "opaque-scene");
    constexpr const char* t19 = "ExponentialHeightFogIntegratedLightScattering";
    for (const auto* ps : {&sprite,&ribbon,&mesh,&mixed,&volume}) Check(ps->Uses(t19, 19, D3D_SIT_TEXTURE), "opt-in PS reflects t19");
    for (const auto* ps : {&oldSprite,&oldVolume,&opaque}) Check(!ps->Uses(t19, 19, D3D_SIT_TEXTURE), "legacy/opaque PS has no t19");
    Check(sprite.Uses("GPUParticles_LinearClamp", 1, D3D_SIT_SAMPLER) && !sprite.Uses("SampColorSampler",0,D3D_SIT_SAMPLER), "sprite fog s1, not s0");
    Check(volume.Uses("GPUParticles_MaterialSampler",1,D3D_SIT_SAMPLER) && !volume.Uses("SampColorSampler",0,D3D_SIT_SAMPLER), "Volume fog s1, not s0");
    Check(sprite.Offset("CameraViewProj") == 128 && volume.Offset("CameraViewProj") == 128, "existing b12 camera VP layout");

    std::array<F, Slices * 2> texels{}, black{};
    for (unsigned z = 0; z < Slices; ++z) for (unsigned x = 0; x < 2; ++x) {
        texels[z*2+x] = { .75f, .9f, .2f, .86f - .04f * float(z) - .13f * float(x) };
        black[z*2+x] = { .8f, .3f, .9f, 0 }; // even opaque fog RGB must not be added
    }
    auto fogView = gpu.Texture(2,1,Slices,DXGI_FORMAT_R32G32B32A32_FLOAT,sizeof(F),texels.data());
    auto zeroView = gpu.Texture(2,1,Slices,DXGI_FORMAT_R32G32B32A32_FLOAT,sizeof(F),black.data());
    auto density = gpu.Texture(1,1,1,DXGI_FORMAT_R32_FLOAT,sizeof(float),&Density);
    constexpr F previousEye{Eye[0]-4, Eye[1]+2, Eye[2], 0};
    std::array<float, 180> frame{};
    std::memcpy(frame.data()+32, Projection.data(), sizeof(Projection));
    std::memcpy(frame.data()+48, Projection.data(), sizeof(Projection));
    std::memcpy(frame.data()+64, Projection.data(), sizeof(Projection));
    std::memcpy(frame.data()+160, Eye.data(), sizeof(Eye));
    std::memcpy(frame.data()+164, previousEye.data(), sizeof(previousEye));
    auto frameBuffer = gpu.Buffer(frame.data(), sizeof(frame));
    gpu.CB(12, frameBuffer.Get());
    std::array<char, 8192> shared{}, feature{};
    std::memcpy(shared.data()+sprite.Offset("CameraData"), CameraData.data(), sizeof(CameraData));
    auto sharedBuffer = gpu.Buffer(shared.data(), sizeof(shared));
    gpu.CB(5, sharedBuffer.Get());
    auto scene = [&](bool enabled, bool volumetric, float fogEnd = 280.f) {
        auto set = [&](const char* name, auto value) {
            std::memcpy(feature.data()+sprite.Offset("exponentialHeightFogSettings",name), &value, sizeof(value));
        };
        set("enabled", uint32_t(enabled)); set("volumetricFogEnabled", uint32_t(volumetric));
        set("fogDensity", 8.f); set("volumetricFogDistance", fogEnd); set("volumetricFogStartDistance", 24.f);
        set("volumetricGridSizeZ", Slices); set("volumetricDepthDistributionScale", 4.f);
        auto data = gpu.Buffer(feature.data(), sizeof(feature));
        gpu.CB(6, data.Get());
    };
    U drawFlags{0,0,7,AlphaOnce};
    auto flags = [&] { auto b = gpu.Buffer(drawFlags.data(), sizeof(drawFlags)); gpu.CB(1,b.Get()); };
    flags();
    auto fragment = [&](float x, float z, bool inMesh, F velocity = {}) {
        Fragment data{{ Eye[0]+x, Eye[1], Eye[2]+z, 0 }, Eye, { uint32_t(inMesh),0,0,0 }, velocity};
        auto b = gpu.Buffer(&data, sizeof(data)); auto* raw = b.Get();
        gpu.context->VSSetConstantBuffers(0,1,&raw);
    };
    Render render{};
    for (auto& key : render.size) key[0] = 128;
    for (auto& key : render.color) key = {1,1,1,1};
    render.slots[0] = ~0u;
    render.base = Base; render.emission = {Emission[0],Emission[1],Emission[2],1};
    render.material = {OpticalDepth,2,0,0}; render.textures = NoTexture; // MATERIAL_EMISSION_CONSTANT
    gpu.Structured(1, render);
    Mesh meshPacket{ Base, Emission, {}, {1,0,1,1}, NoTexture, NoTexture, {0,0,0,3} };
    gpu.Structured(39,meshPacket);
    const std::array<U,4> publication{{{3,0,7,15},{9,0,7,1},{3,0,9,0},{7,15,1,0}}};
    auto drawInfo = gpu.Buffer(publication.data(),sizeof(publication)); gpu.CB(4,drawInfo.Get());

    for (const auto& [ps, name] : std::array<std::pair<const Pixel*, const char*>, 4>{{
            {&sprite,"Sprite"}, {&ribbon,"Ribbon"}, {&mesh,"Mesh"}, {&mixed,"Mixed Mesh/Ribbon"}}}) {
        std::printf("SCENE_FOG_SURFACE=%s\n", name);
        const bool isMesh = ps == &mesh || ps == &mixed;
        fragment(12,96,isMesh);
        scene(false,true);
        gpu.View(19,fogView.Get());
        Expect(gpu.Draw(*ps),Premult(1),"EHF disabled with stale slot");
        scene(true,false);
        Expect(gpu.Draw(*ps),Premult(Analytical(std::hypot(12.f,96.f))),"volume disabled with stale slot");
        scene(true,true,24);
        Expect(gpu.Draw(*ps),Premult(Analytical(std::hypot(12.f,96.f))),"invalid fog distance uses analytical");
        scene(true,true);
        gpu.View(19,nullptr);
        Expect(gpu.Draw(*ps),Premult(Analytical(std::hypot(12.f,96.f))),"null t19 uses analytical");
        gpu.View(19,fogView.Get());
        Expect(gpu.Draw(*ps),Premult(Volumetric(12,96)),"near fragment world UV/depth");
        fragment(-24,192,isMesh);
        Expect(gpu.Draw(*ps),Premult(Volumetric(-24,192)),"far fragment world UV/depth");
        fragment(48,384,isMesh);
        Expect(gpu.Draw(*ps),Premult(Volumetric(48,384)),"fog then analytical tail");
        fragment(12,96,isMesh);
        Expect(gpu.Draw(*ps,false,gpu.over.Get(),Background),Blend(Premult(Volumetric(12,96)),false),"ONE/INV_SRC_ALPHA post-fog color");
        Expect(gpu.Draw(*ps,false,gpu.add.Get(),Background),Blend(Premult(Volumetric(12,96)),true),"ONE/ONE post-fog color");
        gpu.View(19,zeroView.Get());
        Expect(gpu.Draw(*ps,false,gpu.over.Get(),Background),Background,"zero T leaves fogged background intact");
    }
    // Mixed Ribbon/Mesh shader's legacy branch also consumes the fog.
    fragment(12,96,false);
    gpu.View(19,fogView.Get());
    Expect(gpu.Draw(mixed),Premult(Volumetric(12,96)),"mixed transparent fallback is Ribbon PS");
    gpu.View(19,nullptr);
    Expect(gpu.Draw(sprite),gpu.Draw(oldSprite),"same Sprite no-volume material");
    drawFlags[3] = AlphaOnce | BypassFog; flags(); gpu.View(19,fogView.Get());
    Expect(gpu.Draw(sprite),Premult(1),"legacy bypass fog still bypasses");
    drawFlags[3] = AlphaOnce | FogStageLocal | BypassFog; flags();
    Expect(gpu.Draw(sprite),{0,1,0,1},"material stage fog verdict stays green");
    gpu.View(19,zeroView.Get());
    Expect(gpu.Draw(sprite),{0,0,1,1},"fog stage zero-coverage verdict stays blue");
    drawFlags[3] = AlphaOnce; flags();

    // Extracted accessor + real slots: even a deliberately seeded stale slot
    // becomes null when the publication does not authorize this draw.
    globals::d3d::device = gpu.device.Get(); globals::d3d::context = gpu.context.Get();
    globals::game::frameBufferCached = {Projection,Eye3};
    ExponentialHeightFog ehf;
    ExponentialHeightFog::Texture publicationTexture{{fogView.Get()}};
    ehf.integratedLightScattering = &publicationTexture;
    ehf.integratedLightScatteringView = {Projection,Eye3,frameBuffer.Get(),gpu.device.Get(),gpu.context.Get()};
    auto borrow = [&](ID3D11Buffer* buffer, const float3& eye) {
        ehf.BindIntegratedLightScatteringForMainView(gpu.context.Get(),buffer,eye);
        ComPtr<ID3D11ShaderResourceView> bound;
        gpu.context->PSGetShaderResources(19,1,bound.GetAddressOf());
        return bound.Get(); // no borrowed ownership beyond the context binding
    };
    auto eligible = [&] { return borrow(frameBuffer.Get(),Eye3); };
    auto fallback = [&](const char* label) {
        gpu.View(19,zeroView.Get());
        auto* authorized = eligible(); Check(!authorized,label);
        gpu.View(19,authorized);
        Expect(gpu.Draw(sprite),Premult(Analytical(std::hypot(12.f,96.f))),label);
    };
    Check(eligible()==fogView.Get(),"same frame, camera and b12 borrow exact publisher SRV");
    ++globals::engineState.frameCount; fallback("previous frame rejected"); --globals::engineState.frameCount;
    globals::game::frameBufferCached.projection[0] += 1; fallback("same b12 different camera projection rejected");
    globals::game::frameBufferCached.projection = Projection;
    globals::game::frameBufferCached.eye.x += 1; fallback("same b12 different camera origin rejected");
    globals::game::frameBufferCached.eye = Eye3;
    Check(!borrow(frameBuffer.Get(),{Eye3.x+1,Eye3.y,Eye3.z}),"particle eye mismatch rejected");
    Check(!borrow(nullptr,Eye3),"missing b12 prevents authorization");
    auto otherBuffer = gpu.Buffer(frame.data(),sizeof(frame));
    Check(!borrow(otherBuffer.Get(),Eye3),"different same-sized b12 rejected");
    gpu.CB(12,nullptr); gpu.View(19,borrow(nullptr,Eye3));
    Expect(gpu.Draw(sprite),Premult(Analytical(std::hypot(12.f,96.f))),"missing b12 fallback");
    gpu.CB(12,frameBuffer.Get());
    ehf.settings.volumetricFogEnabled = false; fallback("disable after publication"); ehf.settings.volumetricFogEnabled = true;
    ehf.volumetricShadersFailed = true; fallback("failed producer"); ehf.volumetricShadersFailed = false;
    publicationTexture.srv.value = nullptr; fallback("missing SRV rejected"); publicationTexture.srv.value = fogView.Get();
    ehf.InvalidateIntegratedLightScattering(); fallback("invalidated publication rejected");

    Particle p{{Eye[0],Eye[1],Eye[2]+128,0},{0,0,0,1},{1,1,1,1},{0,0,0,0}};
    Metadata metadata{{1,0,0,0, 0,1,0,0, 0,0,1,0, .5f,.5f,.5f,1}, {}, {1,1,1,0}, {1,1,2,0}, {0,1,0,0}};
    VolumeFrame vf{Inverse, Eye, {0,0,1,1}, {0,1,0,0}, {1,0,0,0}};
    auto volumeFrame = gpu.Buffer(&vf,sizeof(vf)); gpu.CB(2,volumeFrame.Get());
    gpu.Structured(0,p); gpu.Structured(2,metadata); gpu.View(3,density.Get());
    scene(false,true); gpu.View(19,fogView.Get());
    Expect(gpu.Draw(volume,true),Integrate(false,false),"volume EHF disabled");
    scene(true,true); gpu.View(19,nullptr);
    Expect(gpu.Draw(volume,true),Integrate(true,false),"volume analytical midpoint fallback");
    Expect(gpu.Draw(volume,true),gpu.Draw(oldVolume,true),"same Volume no-froxel material");
    gpu.View(19,fogView.Get());
    Expect(gpu.Draw(volume,true),Integrate(true,true),"volume froxel ramp integrated at all original midpoints");
    Expect(gpu.Draw(volume,true,gpu.over.Get(),Background),Blend(Integrate(true,true),false),"volume color and coverage over scene");
    gpu.View(19,zeroView.Get());
    Expect(gpu.Draw(volume,true,gpu.over.Get(),Background),Background,"volume full fog: no coverage hole or repeated scattering");
    if (argc > 1 && std::string(argv[1]) == "--motion") {
        const int start = checks;
        constexpr float dt = .125f;
        constexpr F worldVelocity{64,32,0,0};
        constexpr F nativeBackground{.23f,-.34f,.76f,.51f};
        std::memcpy(drawFlags.data(), &dt, sizeof(dt));
        const auto motionExpectation = [&](float z, float alpha, bool moving) {
            // Nonjittered fixture projection has w=z and scales x/y by 2.
            // Previous eye moved by (-4,+2,0), particle by (8,4,0) in this dt.
            const float vx = (moving ? -4.f : 4.f) / z;
            const float vy = (moving ? 6.f : 2.f) / z;
            return F{vx*alpha+nativeBackground[0]*(1-alpha), vy*alpha+nativeBackground[1]*(1-alpha),
                nativeBackground[2], nativeBackground[3]};
        };
        const auto compare = [&](const Pixel& basePS, const Pixel& motionPS, bool slab, const std::string& name,
                                 float depth, float alpha, bool moving, bool additive) {
            auto* baseBlend = additive ? gpu.add.Get() : gpu.over.Get();
            auto* motionBlend = additive ? gpu.addMotion.Get() : gpu.overMotion.Get();
            const F color = gpu.Draw(basePS, slab, baseBlend, Background);
            F motion = nativeBackground;
            drawFlags[3] = AlphaOnce; flags();
            Expect(gpu.Draw(motionPS, slab, motionBlend, Background, &motion), color, name + " flag off RT0");
            Expect(motion, nativeBackground, name + " flag off native RT1");
            motion = nativeBackground;
            drawFlags[3] = AlphaOnce | GPUParticlesSceneMotion::DrawFlag; flags();
            Expect(gpu.Draw(motionPS, slab, motionBlend, Background, &motion), color, name + " exact RT0 coverage");
            Expect(motion, motionExpectation(depth, alpha, moving), name + " coverage and XY only");
        };
        gpu.View(19,fogView.Get());
        const float surfaceAlpha = Premult(Volumetric(12,96))[3];
        for (const auto& [base, name] : std::array<std::pair<const Pixel*, const char*>, 4>{{
                 {&sprite,"sprite"}, {&ribbon,"ribbon"}, {&mesh,"mesh"}, {&mixed,"mixed"}}}) {
            Pixel withMotion(gpu.device.Get(), std::string(name) + "-motion", base->surface);
            fragment(12,96, base == &mesh || base == &mixed, worldVelocity);
            compare(*base,withMotion,false,name,96,surfaceAlpha,true,false);
            fragment(12,96,false);
            compare(*base,withMotion,false,std::string(name) + " camera only",96,surfaceAlpha,false,true);
        }
        p.velocityMaxLife = {worldVelocity[0],worldVelocity[1],worldVelocity[2],1};
        gpu.Structured(0,p);
        float meanDepth = 0;
        const float volumeAlpha = Integrate(true,true,&meanDepth)[3];
        Pixel movingVolume(gpu.device.Get(), "volume-motion");
        compare(volume,movingVolume,true,"volume weighted depth",meanDepth,volumeAlpha,true,false);
        gpu.View(19,zeroView.Get());
        compare(volume,movingVolume,true,"volume zero coverage",1,0,true,false);
        std::printf("PARTICLE_SCENE_MOTION_CHECKS=%d\n", checks-start);
    }
    std::printf("PARTICLE_SCENE_FOG_WARP=%s checks=%d failures=%d\n", failures ? "FAIL" : "PASS", checks, failures);
    return failures ? 1 : 0;
} catch (const std::exception& error) {
    std::printf("PARTICLE_SCENE_FOG_WARP=ERROR %s\n",error.what());
    return 2;
}
