#pragma once
#include <d3d11.h>
#include <winrt/base.h>
#include <cstdint>

namespace GPUParticlesMesh::Integration
{
/** @brief Reuse only exact current-device fixed histogram/counter resources; this changes allocation, not sorting. */
template<class BufferType> bool FixedSortBuffersReusable(ID3D11Device* device,const BufferType* bins,const BufferType* ranks,uint32_t count)
{
    if(!device||!bins||!ranks||bins->resource.get()==ranks->resource.get()||!bins->srv||!bins->uav||!ranks->uav)return false;
    for(const auto* buffer:{bins,ranks}) {
        winrt::com_ptr<ID3D11Device> owner;buffer->resource->GetDevice(owner.put());if(owner.get()!=device)return false;
        D3D11_BUFFER_DESC desc{};buffer->resource->GetDesc(&desc);
        if(desc.ByteWidth!=uint64_t(count)*4||desc.StructureByteStride!=4||desc.Usage!=D3D11_USAGE_DEFAULT||desc.CPUAccessFlags||
            desc.MiscFlags!=D3D11_RESOURCE_MISC_BUFFER_STRUCTURED||desc.BindFlags!=(D3D11_BIND_SHADER_RESOURCE|D3D11_BIND_UNORDERED_ACCESS))return false;
        D3D11_UNORDERED_ACCESS_VIEW_DESC view{};buffer->uav->GetDesc(&view);
        if(view.Format!=DXGI_FORMAT_UNKNOWN||view.ViewDimension!=D3D11_UAV_DIMENSION_BUFFER||view.Buffer.FirstElement||view.Buffer.NumElements!=count||view.Buffer.Flags)return false;
    }
    D3D11_SHADER_RESOURCE_VIEW_DESC view{};bins->srv->GetDesc(&view);
    return view.Format==DXGI_FORMAT_UNKNOWN && view.ViewDimension==D3D11_SRV_DIMENSION_BUFFER && !view.Buffer.FirstElement && view.Buffer.NumElements==count;
}
}
