#pragma once
// Frozen production helpers from before diagnostic instrumentation (2026-11-02).
// Used only as a differential acceptance oracle, not shipped or included by production.
namespace LegacyParticleLightDetail
{
inline ID3D11ShaderResourceView* ShadowView()
{
 return globals::game::renderer->GetDepthStencilData().depthStencils[RE::RENDER_TARGET_DEPTHSTENCIL::kSHADOWMAPS].depthSRV;
}
inline bool DescribeShadow(ID3D11ShaderResourceView* view, uintptr_t& resourceKey, uint32_t& first, uint32_t& count, uint32_t* width = nullptr, uint32_t* height = nullptr)
{
 if (!view) return false;
 D3D11_SHADER_RESOURCE_VIEW_DESC srv{};
 view->GetDesc(&srv);
 if (srv.ViewDimension != D3D11_SRV_DIMENSION_TEXTURE2DARRAY || srv.Texture2DArray.MostDetailedMip != 0) return false;
 winrt::com_ptr<ID3D11Resource> resource;
 view->GetResource(resource.put());
 winrt::com_ptr<ID3D11Texture2D> texture;
 if (FAILED(resource->QueryInterface(__uuidof(ID3D11Texture2D), texture.put_void()))) return false;
 D3D11_TEXTURE2D_DESC desc{};
 texture->GetDesc(&desc);
 if (width) *width = desc.Width;
 if (height) *height = desc.Height;
 first = srv.Texture2DArray.FirstArraySlice;
 count = srv.Texture2DArray.ArraySize;
 resourceKey = reinterpret_cast<uintptr_t>(resource.get());
 return desc.SampleDesc.Count == 1 && desc.Width > 1 && desc.Height > 3 && count > 0 && first < desc.ArraySize && count <= desc.ArraySize - first;
}
template<class Runtime>
inline bool MakeShadow(RE::BSShadowLight* light, Runtime& runtime, uint32_t first, uint32_t count, LightLimitFix::ParticleShadow& out, std::array<int32_t, 8>& ports, std::array<float, 32>& descriptorTransforms)
{
 if (runtime.shadowmapDescriptors.empty() || runtime.shadowmapDescriptors.size() > 2 || !light->light || light->GetIsDirectionalLight()) return false;
 uintptr_t resource{}; uint32_t base{}, slices{}, width{}, height{};
 if (!DescribeShadow(ShadowView(), resource, base, slices, &width, &height)) return false;
 ports = {};
 descriptorTransforms = {};
 auto& desc = runtime.shadowmapDescriptors[0];
 if (!desc.isEnabled || desc.renderTarget != RE::RENDER_TARGET_DEPTHSTENCIL::kSHADOWMAPS || desc.shadowmapIndex < first || desc.shadowmapIndex - first >= count) return false;
 const bool parabolic = light->GetIsParabolicLight();
 if ((!parabolic && !light->GetIsFrustumLight()) || light->shadowMapCount == 0 || light->shadowMapCount > 2) return false;
 const float radius = light->light->GetLightRuntimeData().radius.x;
 const float bias = runtime.shadowBiasScale * 0.00025f;
 if (!std::isfinite(radius) || radius <= 0 || !std::isfinite(bias) || bias < 0 || bias > 1) return false;
 const auto* matrix = reinterpret_cast<const DirectX::XMFLOAT4X4*>(&desc.lightTransform);
 const float* values = reinterpret_cast<const float*>(matrix);
 for (uint32_t i = 0; i < 16; ++i) if (!std::isfinite(values[i])) return false;
 const auto transform = DirectX::XMLoadFloat4x4(matrix);
 const float determinant = DirectX::XMVectorGetX(DirectX::XMMatrixDeterminant(transform));
 if (!std::isfinite(determinant) || std::abs(determinant) < 1e-20f) return false;
 uint32_t partIndex = 0;
 for (auto& part : runtime.shadowmapDescriptors) {
  if (!part.isEnabled || part.shadowmapIndex != desc.shadowmapIndex || part.renderTarget != desc.renderTarget) return false;
  std::memcpy(ports.data() + partIndex * 4, &part.port, sizeof(part.port));
  std::memcpy(descriptorTransforms.data() + partIndex * 16, &part.lightTransform, sizeof(part.lightTransform));
  for (uint32_t element = 0; element < 16; ++element) if (!std::isfinite(descriptorTransforms[partIndex * 16 + element])) return false;
  const auto* rectangle = ports.data() + partIndex * 4;
  if (rectangle[0] < 0 || rectangle[1] < 0 || rectangle[2] < 0 || rectangle[3] < 0 || static_cast<uint32_t>(rectangle[0]) > width || static_cast<uint32_t>(rectangle[1]) > width || static_cast<uint32_t>(rectangle[2]) > height || static_cast<uint32_t>(rectangle[3]) > height || part.port.GetWidth() != static_cast<int32_t>(width) || (part.port.GetHeight() != static_cast<int32_t>(height) && !(parabolic && light->shadowMapCount == 2 && part.port.GetHeight() == static_cast<int32_t>(height / 2)))) return false;
  ++partIndex;
 }
 out = {};
 std::memcpy(&out.transform, matrix, sizeof(out.transform));
 out.parameters = { parabolic ? (light->shadowMapCount == 2 ? 2.f : 1.f) : 0.f, radius, bias, 1.f };
 out.metadata[0] = desc.shadowmapIndex - first;
 out.metadata[1] = globals::state->frameCount;
 return true;
}
}
