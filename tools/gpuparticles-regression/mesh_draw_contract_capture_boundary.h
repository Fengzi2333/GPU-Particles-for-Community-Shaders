#pragma once
// Explicit external producer boundaries ONLY. CaptureMeshPixelInputs itself is verbatim production code.
#include "mesh_draw_contract_limits.generated.h"
namespace MeshCaptureBoundary {
 inline ParticleLighting::PixelInputs common;
 inline unsigned commonCalls=0;
 struct PublishedView { Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> resource; ID3D11ShaderResourceView* get()const{return resource.Get();} };
 struct SpecularPublication {std::array<PublishedView,2> views;uint32_t generation=0;bool complete=false;};
 struct SpecularProducer {SpecularPublication publication;unsigned calls=0;SpecularPublication GetParticleSpecularResources(){++calls;return publication;}};
 struct ReadyBoundary {bool verdict=false;mutable unsigned calls=0;mutable uint32_t requestedFrame=0,requestedLimit=0;bool Ready(uint32_t frame,uint32_t limit)const{++calls;requestedFrame=frame;requestedLimit=limit;return verdict;}};
}
struct LightLimitFix {static constexpr uint32_t MAX_LIGHTS=MESH_DRAW_CONTRACT_MAX_LIGHTS;bool loaded=false;struct Snapshot{MeshCaptureBoundary::ReadyBoundary publication;}particleSnapshot;};
namespace globals::features {inline MeshCaptureBoundary::SpecularProducer dynamicCubemaps;inline LightLimitFix lightLimitFix;}
namespace ParticleLighting {inline PixelInputs CapturePixelInputs(ID3D11DeviceContext*,Frame&){++MeshCaptureBoundary::commonCalls;return MeshCaptureBoundary::common;}}
