#pragma once
#include "GPUParticlesMeshAsset.h"
#include "GPUParticlesMeshGpu.h"
#include <stdexcept>

namespace GPUParticlesMesh::Integration
{
/** @brief Mesh rejects unsafe raw texture fields before the shared legacy parser can warn-and-unbind them. */
template<class Getter,class Warning> Asset::Result<GPUParticlesMaterial::Definition> ParseMaterial(Getter get,Warning warn)
{
    for(const char* key:{"BaseColorTexture","OpacityTexture","EmissionTexture"})if(const char* raw=get(key)){
        const auto path=GPUParticlesMaterial::Trim(raw);
        if(!path.empty() && !Paths::SafeRelative(path))return Asset::Fail(Asset::ErrorCode::Path,std::string(key)+": unsafe Mesh texture reference; definition rejected");
    }
    return GPUParticlesMaterial::Parse(get,warn);
}

/** @brief Resolves authored global then stable-slot fields without erasing unauthored importer values. */
template<class Emitter> Asset::MaterialSource ResolveMaterial(const Asset::MaterialSource& material, const Emitter& e)
{
    auto resolved = material;
    if(!resolved.explicitMetallicRoughness){resolved.metallic=e.mesh.surface.metallic;resolved.roughness=e.mesh.surface.roughness;resolved.ambientOcclusion=e.mesh.surface.occlusion;}
    const auto override = e.meshSurfaces.find(material.name);
    const auto& surface = override == e.meshSurfaces.end() ? e.mesh.surface : override->second;
    const auto applySurface = [&](const std::string& name,const Surface& authored) {
        const auto found=e.meshSurfaceAuthored.find(name); const uint32_t mask=found==e.meshSurfaceAuthored.end()?0:found->second;
        if(mask&1)resolved.metallic=authored.metallic; if(mask&2)resolved.roughness=authored.roughness; if(mask&4)resolved.ambientOcclusion=authored.occlusion;
        Asset::TextureSource* textures[]{&resolved.normalTexture,&resolved.metallicTexture,&resolved.roughnessTexture,&resolved.ambientOcclusionTexture};
        for(uint32_t channel=0;channel<4;++channel)if(mask&(1u<<(channel+3))){textures[channel]->path=authored.textures[channel];textures[channel]->colorSpace=Asset::ColorSpace::Linear;}
        for(uint32_t channel=0;channel<3;++channel)if(mask&(1u<<(channel+7)))textures[channel+1]->channel=authored.channels[channel];
    };
    applySurface("",e.mesh.surface);if(override!=e.meshSurfaces.end())applySurface(material.name,surface);
    const auto applyMaterial=[&](const std::string& name){
        const auto found=e.meshMaterialInputs.find(name);if(found==e.meshMaterialInputs.end())return;
        const auto& m=found->second;const uint32_t mask=e.meshMaterialAuthored.at(name);
        if(mask&1)for(size_t c=0;c<3;++c)resolved.baseColor[c]=m.baseColor[c];
        if(mask&2)resolved.baseColor[3]=m.opacity;
        if(mask&16)resolved.baseColorTexture.path=m.textures[0];if(mask&32){resolved.opacityTexture.path=m.textures[1];resolved.opacityTexture.channel=0;}
        if(mask&64){resolved.emissionTexture.path=m.textures[3];resolved.emission={1,1,1};}
        if((mask&4)&&resolved.emissionTexture.path.empty())resolved.emission=m.emissionColor;
    };
    const bool slotReplacement=e.meshMaterials.contains(material.name);
    if(!slotReplacement){
        float strength=1;
        if(const auto global=e.meshMaterialInputs.find("");global!=e.meshMaterialInputs.end()){
            if(e.meshFallback)resolved.emission=global->second.textures[3].empty()?global->second.emissionColor:Asset::Float3{1,1,1};
            if(global->second.emissionStrengthSpecified)strength=global->second.emissionStrength;
        }
        if(!e.meshFallback)applyMaterial("");applyMaterial(material.name);
        if(const auto slot=e.meshMaterialInputs.find(material.name);slot!=e.meshMaterialInputs.end()&&slot->second.emissionStrengthSpecified)strength=slot->second.emissionStrength;
        for(auto& channel:resolved.emission)channel*=strength;
    }
    resolved.explicitMetallicRoughness=true;
    return resolved;
}

/** @brief Converts importer linear factors to the existing 112B surface packet; no lighting-mode inference. */
inline SurfaceGpu SurfaceConstants(const Asset::MaterialSource& source, const Surface& authored)
{
    if (source.opacityTexture.channel > 3) throw std::invalid_argument("Mesh opacity source channel");
    SurfaceGpu output;
    output.baseOpacity = {source.baseColor[0],source.baseColor[1],source.baseColor[2],source.baseColor[3]};
    output.emission = {source.emission[0],source.emission[1],source.emission[2],0};
    output.parameters = {source.explicitMetallicRoughness ? source.metallic : authored.metallic,
        std::clamp(source.explicitMetallicRoughness ? source.roughness : authored.roughness,.04f,1.f),
        source.explicitMetallicRoughness ? source.ambientOcclusion : authored.occlusion,authored.dielectricF0};
    output.normalParameters = {authored.normalStrength,static_cast<float>(authored.normalEncoding),1,1};
    output.channelsAndFlags = {authored.channels[0],authored.channels[1],authored.channels[2],
        (authored.shading==Shading::Unlit?1u:0u)|(authored.doubleSided?2u:0u)|(authored.vertexColor?4u:0u)|(source.opacityTexture.channel<<3)};
    return output;
}
}
