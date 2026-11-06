#define NOMINMAX
#include "GPUParticlesVolumeData.h"
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <fstream>
#include <iterator>
#include <limits>
#include <stdexcept>
#include <vector>
#include <wrl/client.h>
using Microsoft::WRL::ComPtr;
struct CameraInput
{
    DirectX::XMFLOAT4X4 cameraView{}, cameraProj{}, cameraViewProj{};
    unsigned padding0 = 0;
};
static constexpr unsigned kPerFrameFlagTerrainViewProj = 1u << 5;
// Generated verbatim from GPUParticles::Draw's real matrix construction block.
#include "volume_camera_under_test.h"
struct Four { float x, y, z, w; };
struct Particle { Four positionLife{}, velocityMaxLife{}, sizeColor{}; unsigned indexPadding[4]{}; };
static_assert(sizeof(Particle) == 64);
static void HR(HRESULT result)
{
    if (FAILED(result)) throw std::runtime_error("camera D3D11 failure");
}
static Four ColumnMultiply(const DirectX::XMFLOAT4X4& matrix, Four input)
{
    const float* m = &matrix._11;
    const float v[] = {input.x,input.y,input.z,input.w};
    Four result{}; float* out = &result.x;
    for (unsigned r = 0; r < 4; ++r)
        for (unsigned k = 0; k < 4; ++k) out[r] += m[4*r+k]*v[k];
    return result;
}
int main(int argc, char** argv)
try {
    if (argc != 2) return 2;
    int checks = 0, failures = 0;
    auto check = [&](bool ok, const char* label) {
        ++checks; if (!ok) { ++failures; std::printf("FAIL %s\n",label); }
    };
    std::ifstream stream(argv[1],std::ios::binary);
    std::vector<char> code((std::istreambuf_iterator<char>(stream)),{});
    if (code.empty()) throw std::runtime_error("missing camera shader");
    ComPtr<ID3D11ShaderReflection> reflection;
    HR(D3DReflect(code.data(),code.size(),IID_PPV_ARGS(&reflection)));
    auto reflectionBuffer = [&](const char* name) {
        D3D11_SHADER_BUFFER_DESC description{};
        HR(reflection->GetConstantBufferByName(name)->GetDesc(&description));
        return std::vector<unsigned char>(description.Size);
    };
    auto put = [&](std::vector<unsigned char>& bytes,const char* cb,const char* name,const void* data,size_t count) {
        D3D11_SHADER_VARIABLE_DESC variable{};
        HR(reflection->GetConstantBufferByName(cb)->GetVariableByName(name)->GetDesc(&variable));
        if (variable.StartOffset+count>bytes.size()) throw std::runtime_error("camera reflection overflow");
        std::memcpy(bytes.data()+variable.StartOffset,data,count);
    };
    auto emitterBytes = reflectionBuffer("EmitterCB");
    auto perFrameBytes = reflectionBuffer("PerFrameCB");
    ComPtr<ID3D11Device> device; ComPtr<ID3D11DeviceContext> context;
    HR(D3D11CreateDevice(nullptr,D3D_DRIVER_TYPE_WARP,nullptr,0,nullptr,0,D3D11_SDK_VERSION,&device,nullptr,&context));
    auto buffer = [&](UINT bytes,UINT stride,UINT flags,const void* data) {
        D3D11_BUFFER_DESC descriptor{};
        descriptor.ByteWidth=bytes;descriptor.Usage=D3D11_USAGE_DEFAULT;descriptor.BindFlags=flags;
        if (stride) {descriptor.MiscFlags=D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;descriptor.StructureByteStride=stride;}
        D3D11_SUBRESOURCE_DATA initial{};initial.pSysMem=data;
        ComPtr<ID3D11Buffer> result;
        HR(device->CreateBuffer(&descriptor,data?&initial:nullptr,&result));return result;
    };
    Particle particle{};particle.velocityMaxLife.w=1;particle.sizeColor={1,1,1,1};
    Four zero{};
    auto particleBuffer=buffer(sizeof(Particle),sizeof(Particle),D3D11_BIND_SHADER_RESOURCE,&particle);
    auto pointBuffer=buffer(sizeof(Four),sizeof(Four),D3D11_BIND_SHADER_RESOURCE,&zero);
    auto emitterBuffer=buffer(UINT(emitterBytes.size()),0,D3D11_BIND_CONSTANT_BUFFER,emitterBytes.data());
    auto perFrameBuffer=buffer(UINT(perFrameBytes.size()),0,D3D11_BIND_CONSTANT_BUFFER,perFrameBytes.data());
    auto volumeFrameBuffer=buffer(sizeof(GPUParticlesVolume::Frame),0,D3D11_BIND_CONSTANT_BUFFER,nullptr);
    auto output=buffer(2*sizeof(Four),sizeof(Four),D3D11_BIND_UNORDERED_ACCESS,nullptr);
    ComPtr<ID3D11ShaderResourceView> particleView,pointView;
    HR(device->CreateShaderResourceView(particleBuffer.Get(),nullptr,&particleView));
    HR(device->CreateShaderResourceView(pointBuffer.Get(),nullptr,&pointView));
    ComPtr<ID3D11UnorderedAccessView> uav;
    HR(device->CreateUnorderedAccessView(output.Get(),nullptr,&uav));
    D3D11_BUFFER_DESC stagingDesc{};stagingDesc.ByteWidth=2*sizeof(Four);
    stagingDesc.Usage=D3D11_USAGE_STAGING;stagingDesc.CPUAccessFlags=D3D11_CPU_ACCESS_READ;
    ComPtr<ID3D11Buffer> staging;HR(device->CreateBuffer(&stagingDesc,nullptr,&staging));
    ComPtr<ID3D11ComputeShader> shader;HR(device->CreateComputeShader(code.data(),code.size(),nullptr,&shader));
    context->CSSetShader(shader.Get(),nullptr,0);
    ID3D11ShaderResourceView* resources[]={particleView.Get(),nullptr,nullptr,pointView.Get()};
    context->CSSetShaderResources(0,4,resources);
    ID3D11Buffer* constants[]={emitterBuffer.Get(),perFrameBuffer.Get(),volumeFrameBuffer.Get()};
    context->CSSetConstantBuffers(0,3,constants);
    unsigned dispatches=0;
    for (unsigned projection=0;projection<3;++projection) {
        auto projectionRow=projection==0?DirectX::XMMatrixPerspectiveFovLH(1.1f,1.7f,.5f,1000.f):
            projection==1?DirectX::XMMatrixPerspectiveOffCenterLH(-.4f,.7f,-.3f,.5f,.5f,500.f):
            DirectX::XMMatrixPerspectiveFovLH(.9f,1.3f,1000.f,.5f);
        for (unsigned rotation=0;rotation<3;++rotation) {
            CameraInput input{};
            const auto rotationRow=DirectX::XMMatrixRotationRollPitchYaw(.13f*float(rotation),.21f*float(rotation),-.17f*float(rotation));
            DirectX::XMStoreFloat4x4(&input.cameraView,DirectX::XMMatrixTranspose(rotationRow));
            DirectX::XMStoreFloat4x4(&input.cameraProj,DirectX::XMMatrixTranspose(projectionRow));
            // Deliberately distinct VP path: selecting the normal V/P pair must
            // not accidentally pass the terrain selector test.
            const auto alternate=DirectX::XMMatrixPerspectiveOffCenterLH(-.6f,.8f,-.5f,.4f,.5f,700.f);
            DirectX::XMStoreFloat4x4(&input.cameraViewProj,DirectX::XMMatrixTranspose(rotationRow*alternate));
            for (unsigned terrain=0;terrain<2;++terrain) {
                input.padding0=terrain?kPerFrameFlagTerrainViewProj:0;
                GPUParticlesVolume::Frame frame{};
                check(BuildProductionInverse(input,frame),"finite production constructor accepts camera");
                for (unsigned eyeCase=0;eyeCase<2;++eyeCase) {
                    Four eye=eyeCase?Four{4096,-2048,512,0}:Four{};frame.eye={eye.x,eye.y,eye.z,0};
                    put(perFrameBytes,"PerFrameCB","GPUParticles_CameraView",&input.cameraView,sizeof(input.cameraView));
                    put(perFrameBytes,"PerFrameCB","GPUParticles_CameraProj",&input.cameraProj,sizeof(input.cameraProj));
                    put(perFrameBytes,"PerFrameCB","GPUParticles_CameraViewProj",&input.cameraViewProj,sizeof(input.cameraViewProj));
                    put(perFrameBytes,"PerFrameCB","GPUParticles_CameraPosAdjust",&eye,sizeof(eye));
                    put(perFrameBytes,"PerFrameCB","GPUParticles_Flags",&input.padding0,sizeof(input.padding0));
                    context->UpdateSubresource(perFrameBuffer.Get(),0,nullptr,perFrameBytes.data(),0,0);
                    context->UpdateSubresource(volumeFrameBuffer.Get(),0,nullptr,&frame,0,0);
                    for (Four relative : {Four{3,2,20,1},Four{-4,1,30,1},Four{10,-5,40,1}}) {
                        particle.positionLife={eye.x+relative.x,eye.y+relative.y,eye.z+relative.z,0};
                        context->UpdateSubresource(particleBuffer.Get(),0,nullptr,&particle,0,0);
                        ID3D11UnorderedAccessView* outputs[]={uav.Get()};context->CSSetUnorderedAccessViews(0,1,outputs,nullptr);
                        context->Dispatch(1,1,1);++dispatches;
                        ID3D11UnorderedAccessView* empty[]={nullptr};context->CSSetUnorderedAccessViews(0,1,empty,nullptr);
                        context->CopyResource(staging.Get(),output.Get());
                        D3D11_MAPPED_SUBRESOURCE mapped{};HR(context->Map(staging.Get(),0,D3D11_MAP_READ,0,&mapped));
                        std::array<Four,2> values{};std::memcpy(values.data(),mapped.pData,sizeof(values));context->Unmap(staging.Get(),0);
                        auto viewPoint=ColumnMultiply(input.cameraView,relative);viewPoint.w=1;
                        const auto expectedClip=terrain?ColumnMultiply(input.cameraViewProj,relative):ColumnMultiply(input.cameraProj,viewPoint);
                        const float* clip=&values[0].x;const float* expected=&expectedClip.x;
                        for (unsigned channel=0;channel<4;++channel)
                            check(std::isfinite(clip[channel])&&std::abs(clip[channel]-expected[channel])<.0002f,"actual RenderVS column projection");
                        const float* reconstructed=&values[1].x;const float* world=&particle.positionLife.x;
                        for (unsigned channel=0;channel<3;++channel) {
                            const bool valid=std::isfinite(reconstructed[channel])&&std::abs(reconstructed[channel]-world[channel])<.02f;
                            check(valid,terrain?"production terrain VP to Volume world roundtrip":"production V/P to Volume world roundtrip");
                            if (!valid && failures<12) std::printf("  got=%g expected=%g projection=%u rotation=%u terrain=%u\n",reconstructed[channel],world[channel],projection,rotation,terrain);
                        }
                    }
                }
            }
        }
    }
    CameraInput singular{};GPUParticlesVolume::Frame frame{};
    check(!BuildProductionInverse(singular,frame),"singular pair rejected");
    DirectX::XMStoreFloat4x4(&singular.cameraViewProj,DirectX::XMMatrixIdentity());
    singular.padding0=kPerFrameFlagTerrainViewProj;
    check(BuildProductionInverse(singular,frame),"terrain VP ignores unused singular pair");
    singular.cameraViewProj._11=std::numeric_limits<float>::quiet_NaN();
    check(!BuildProductionInverse(singular,frame),"nonfinite selected camera rejected");
    std::printf("VOLUME_CAMERA_CHECKS=%d FAILED=%d GPU_DISPATCHES=%u\n",checks,failures,dispatches);
    return failures?1:0;
} catch (const std::exception& error) {std::printf("ERROR %s\n",error.what());return 2;}
