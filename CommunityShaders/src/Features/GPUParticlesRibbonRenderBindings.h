#pragma once
#include <d3d11.h>
namespace GPUParticlesRibbon
{
 /** @brief Narrow Ribbon draw slots; optional geometry stages use the existing Cross DrawBindings guard. */
 class RenderBindings
 {
  ID3D11DeviceContext* context;
  ID3D11ShaderResourceView* views[4]{};
  ID3D11Buffer* constants{};
  ID3D11SamplerState* sampler{};
  ID3D11RasterizerState* rasterizer{};
 public:
  explicit RenderBindings(ID3D11DeviceContext* c):context(c) {c->VSGetShaderResources(6,4,views);c->VSGetConstantBuffers(3,1,&constants);c->PSGetSamplers(2,1,&sampler);c->RSGetState(&rasterizer);}
  /** @brief Restores the inherited rasterizer before a legacy draw after Ribbon. */
  void RestoreRasterizer(){context->RSSetState(rasterizer);}
  RenderBindings(const RenderBindings&)=delete;
  RenderBindings& operator=(const RenderBindings&)=delete;
  ~RenderBindings(){ID3D11ShaderResourceView* empty[4]{};context->VSSetShaderResources(6,4,empty);context->VSSetConstantBuffers(3,1,&constants);context->PSSetSamplers(2,1,&sampler);context->VSSetShaderResources(6,4,views);for(auto* view:views)if(view)view->Release();if(constants)constants->Release();if(sampler)sampler->Release();context->RSSetState(rasterizer);if(rasterizer)rasterizer->Release();}
 };
}
