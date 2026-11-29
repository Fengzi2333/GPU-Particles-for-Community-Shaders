#pragma once
#include <d3d11.h>
#include "GPUParticlesCrossBindings.h"

namespace GPUParticlesMesh
{
/** @brief Exact narrow draw window; outer particle pass retains OM/viewport ownership. */
class MainDrawBindings
{
    ID3D11DeviceContext* context;
    GPUParticlesCross::DrawBindings stages;
    ID3D11VertexShader* vertex{};
    ID3D11PixelShader* pixel{};
    ID3D11ClassInstance* vertexInstances[256]{}, *pixelInstances[256]{};
    UINT vertexCount = 256, pixelCount = 256;
    ID3D11Buffer* vertexConstants[5]{}, *pixelConstants[10]{};
    ID3D11ShaderResourceView* vertexViews[16]{}, *pixelViews[8]{};
    ID3D11SamplerState* sampler{}, *ribbonSampler{};
    ID3D11RasterizerState* rasterizer{};
    ID3D11InputLayout* layout{};
    D3D11_PRIMITIVE_TOPOLOGY topology{};
    template<class T> static void Release(T* value) { if (value) value->Release(); }
public:
    explicit MainDrawBindings(ID3D11DeviceContext* c) : context(c), stages(c)
    {
        c->VSGetShader(&vertex, vertexInstances, &vertexCount); c->PSGetShader(&pixel, pixelInstances, &pixelCount);
        c->VSGetConstantBuffers(0, 5, vertexConstants); c->PSGetConstantBuffers(0, 10, pixelConstants);
        c->VSGetShaderResources(0, 16, vertexViews); c->PSGetShaderResources(39, 8, pixelViews);
        c->PSGetSamplers(2, 1, &ribbonSampler); c->PSGetSamplers(4, 1, &sampler); c->RSGetState(&rasterizer);
        c->IAGetPrimitiveTopology(&topology); c->IAGetInputLayout(&layout);
    }
    ~MainDrawBindings()
    {
        ID3D11ShaderResourceView* empty[16]{};
        context->VSSetShaderResources(0,16,empty); context->PSSetShaderResources(39,8,empty);
        context->VSSetShader(vertex, vertexInstances, vertexCount); context->PSSetShader(pixel, pixelInstances, pixelCount);
        context->VSSetConstantBuffers(0,5,vertexConstants); context->PSSetConstantBuffers(0,10,pixelConstants);
        context->VSSetShaderResources(0,16,vertexViews); context->PSSetShaderResources(39,8,pixelViews);
        context->PSSetSamplers(2,1,&ribbonSampler); context->PSSetSamplers(4,1,&sampler); context->RSSetState(rasterizer);
        context->IASetPrimitiveTopology(topology); context->IASetInputLayout(layout);
        Release(vertex); Release(pixel); Release(sampler); Release(ribbonSampler); Release(rasterizer); Release(layout);
        for(auto* value:vertexInstances) Release(value); for(auto* value:pixelInstances) Release(value);
        for(auto* value:vertexConstants) Release(value); for(auto* value:pixelConstants) Release(value);
        for(auto* value:vertexViews) Release(value); for(auto* value:pixelViews) Release(value);
    }
    MainDrawBindings(const MainDrawBindings&) = delete;
    MainDrawBindings& operator=(const MainDrawBindings&) = delete;
};
}
