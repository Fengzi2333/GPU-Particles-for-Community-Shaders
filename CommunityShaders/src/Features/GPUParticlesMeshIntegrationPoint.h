#pragma once
#include <d3d11.h>
#include <winrt/base.h>
#include <cstdint>
#include <vector>
#include <algorithm>
#include <stdexcept>
#include <span>

namespace GPUParticlesMesh::Integration
{
/** @brief Nominal Mesh-attributable shared point allocations, retained through actual GPU EVENT completion. */
class PointLedger
{
    struct Entry {
        winrt::com_ptr<ID3D11Buffer> buffer;
        winrt::com_ptr<ID3D11Query> completion;
        uint64_t bytes = 0;
    };
    std::vector<Entry> entries;
    winrt::com_ptr<ID3D11Device> device;
    winrt::com_ptr<ID3D11DeviceContext> context;
public:
    PointLedger(ID3D11Device* d,ID3D11DeviceContext* c) {device.copy_from(d);context.copy_from(c);}
    uint64_t Bytes() const noexcept {uint64_t bytes=0;for(const auto& entry:entries)bytes+=entry.bytes;return bytes;}
    uint64_t CPUBytes() const noexcept {return sizeof(*this)+entries.capacity()*sizeof(Entry)+64;}
    void Reserve(size_t candidates) {entries.reserve(entries.size()+candidates);}
    bool Current(ID3D11Device* d,ID3D11DeviceContext* c) const noexcept {return device.get()==d&&context.get()==c;}
    void ReclassifyBaseline(ID3D11Buffer* buffer) noexcept {
        for(auto& entry:entries)if(entry.buffer.get()==buffer&&!entry.completion)entry.bytes=0;
    }
    /** @brief Pre-reserved commit before Map/dispatch. A replacement's last use precedes this EVENT. */
    void Replace(ID3D11Buffer* oldBuffer,ID3D11Buffer* candidate,uint64_t charge) {
        auto old=std::find_if(entries.begin(),entries.end(),[&](const Entry& entry){return entry.buffer.get()==oldBuffer&&!entry.completion;});
        winrt::com_ptr<ID3D11Query> query;
        if(old!=entries.end() && old->bytes) {
            D3D11_QUERY_DESC desc{D3D11_QUERY_EVENT,0};
            DX::ThrowIfFailed(device->CreateQuery(&desc,query.put()));
            Util::SetResourceName(query.get(),"GPUParticles::MeshPointRetirement");
        }
        if(charge) {
            if(entries.size()==entries.capacity())throw std::logic_error("Mesh point ledger not reserved");
            D3D11_BUFFER_DESC desc{};candidate->GetDesc(&desc);
            if(charge>desc.ByteWidth)throw std::logic_error("Mesh point charge exceeds actual ByteWidth");
        }
        // No allocating or fallible operations after submission of the retirement marker.
        if(query){context->End(query.get());old->completion=std::move(query);}
        if(charge){Entry entry;entry.buffer.copy_from(candidate);entry.bytes=charge;entries.push_back(std::move(entry));}
    }
    void Poll() noexcept {
        const bool removed=FAILED(device->GetDeviceRemovedReason());
        std::erase_if(entries,[&](Entry& entry){
            if(!entry.bytes)return true;
            if(!entry.completion)return false;
            BOOL complete=FALSE;return removed||(context->GetData(entry.completion.get(),&complete,sizeof(complete),D3D11_ASYNC_GETDATA_DONOTFLUSH)==S_OK&&complete);
        });
    }
};

/** @brief Only surfaces referenced by normalized triangles request PBR point inputs; unused slots do not. */
template<class Flags> bool UsedPBRMaterials(std::span<const uint32_t> materials,uint32_t count,Flags flags)
{
    bool requested=false;
    for(auto material:materials){if(material>=count)throw std::invalid_argument("Mesh point material outside asset");requested=requested||(flags(material)&1u)==0;}
    return requested;
}

/** @brief Legacy slots must form the prefix reserved before Mesh by LoadEmitters; Mesh needs no center RGB. */
struct PointCenterPlan {
    uint32_t legacyEnd=0,firstMesh=UINT32_MAX;
    bool requested=false,valid=true;
    void Add(bool mesh,bool lit,uint32_t base,uint32_t quota,uint32_t capacity) noexcept {
        if(!mesh&&lit)requested=true;
        if(!quota)return;
        if(base>=capacity||quota>capacity-base){valid=false;return;}
        if(mesh)firstMesh=std::min(firstMesh,base);else legacyEnd=std::max(legacyEnd,base+quota);
    }
    uint32_t Count() const noexcept {return !valid||firstMesh<legacyEnd?UINT32_MAX:requested?legacyEnd:0;}
};

/** @brief Checked prospective allocations; existing/retired charges remain in the shared ledger. */
struct PointAllocationPlan {
    uint64_t candidateBytes=0;
    bool valid=true;
    bool Add(uint64_t count,uint64_t stride) noexcept {
        if(!valid||!count||count>(1u<<27)||!stride||stride>UINT32_MAX/count){valid=false;return false;}
        const uint64_t bytes=count*stride;
        if(bytes>UINT64_MAX-candidateBytes){valid=false;return false;}
        candidateBytes+=bytes;return true;
    }
};
}
