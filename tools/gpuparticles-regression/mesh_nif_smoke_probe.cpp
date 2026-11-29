#include "../../CommunityShaders/src/Features/GPUParticlesMeshFiles.h"
#include "../../CommunityShaders/src/Features/GPUParticlesMeshNif.h"
#include "../../CommunityShaders/src/Features/GPUParticlesMeshIntegrationMaterial.h"
#include <ClibUtil/detail/SimpleIni.h>
#include <iostream>
#include <span>
#include <stdexcept>

namespace {
using namespace GPUParticlesMesh;
int checks = 0;
void Check(bool okay, const char* message) { ++checks; if (!okay) throw std::runtime_error(message); }
struct Reader {
    std::string_view bytes; size_t position = 0;
    template<class T> T Read() { Check(position <= bytes.size() && sizeof(T) <= bytes.size() - position, "bounded NIF field"); T value; std::memcpy(&value, bytes.data() + position, sizeof value); position += sizeof value; return value; }
    std::string_view Slice(size_t count) { Check(position <= bytes.size() && count <= bytes.size() - position, "bounded NIF slice"); auto result = bytes.substr(position, count); position += count; return result; }
    std::string Text() { const auto size = Read<uint32_t>(); Check(size < 1048576, "bounded NIF string"); return std::string(Slice(size)); }
};
template<class T> T At(std::string_view data, size_t offset) { Reader reader{data, offset}; return reader.Read<T>(); }
}
int main(int argc, char** argv) {
    try {
        const bool pbr = argc == 3 && std::string_view(argv[2]) == "pbr";
        Check(argc == 2 || pbr, "explicit packaged Data root and optional pbr mode");
        const std::filesystem::path dataRoot = argv[1];
        CSimpleIniA ini; ini.SetUnicode();
        Check(ini.LoadFile((dataRoot / "SKSE/Plugins/GPUParticles/Emitters/000_mesh_smoke_test.ini").string().c_str()) >= 0, "actual SimpleIni load");
        auto config = Parse([&](const char* section, const char* key) { return ini.GetValue(section, key); },
            [](const char* section, const char* key, const char* text) { throw std::runtime_error(std::string(section) + "/" + key + ": " + text); });
        Check(config.valid && config.format == AssetFormat::NIF && config.surface.shading == (pbr ? Shading::PBR : Shading::Unlit), "explicit NIF configuration uses requested shading");
        Check(!config.surface.doubleSided && !config.surface.vertexColor && !config.flipV, "single-sided original UV without vertex tint");
        Check(config.axisScale.x == 1 && config.axisScale.y == 1 && config.axisScale.z == 1, "no mirrored axes masking facing");
        Check(config.orientationSource == GPUParticlesCross::Source::World && config.orientationUpdate == GPUParticlesCross::UpdateMode::AtSpawn, "fixed world birth frame");
        for (const auto vector : {config.eulerDegrees, config.initialDegrees, config.randomDegreesMin, config.randomDegreesMax,
            config.angularDegreesMin, config.angularDegreesMax})
            Check(vector.x == 0 && vector.y == 0 && vector.z == 0, "no authored rotation masking facing");
        Check(ini.GetLongValue("Emitter", "MaxParticles", 0) == 1 && ini.GetLongValue("Burst", "Count", 0) == 1 && ini.GetLongValue("Burst", "Cycles", 0) == 1, "one immediate static marker");
        Check(ini.GetDoubleValue("Emission", "SpawnRate", -1) == 0 && ini.GetDoubleValue("Life", "LifeMin", 0) == 3600, "no continual statue spawning");
        auto parsedMaterial = Integration::ParseMaterial([&](const char* key) { return ini.GetValue("MeshMaterial", key); },
            [](const char* key) { throw std::runtime_error(std::string("material field: ") + key); });
        Check(bool(parsedMaterial) && ini.GetValue("MeshMaterial", "BaseColor"), "complete explicit material replacement");
        if (pbr) {
            Check(parsedMaterial->textures[0] == "textures/architecture/winterhold/magestatue_d.dds", "original diffuse reference enabled");
            Check(config.surface.textures[0] == "textures/architecture/winterhold/magestatue_n.dds", "original tangent normal reference enabled");
            for (size_t index = 1; index < parsedMaterial->textures.size(); ++index)
                Check(parsedMaterial->textures[index].empty(), "no opacity/emission texture masking surface");
            for (size_t index = 1; index < config.surface.textures.size(); ++index)
                Check(config.surface.textures[index].empty(), "no invented metallic/roughness/AO texture");
            for (const auto channel : parsedMaterial->baseColor) Check(channel == 1, "white material multiplier preserves texture");
            Check(config.surface.metallic == 0 && std::abs(config.surface.roughness - .65f) < 1e-6f && config.surface.occlusion == 1 &&
                std::abs(config.surface.dielectricF0 - .04f) < 1e-6f, "explicit dielectric PBR subset parameters");
            Check(config.surface.normalEncoding == NormalEncoding::XYZ && config.surface.normalStrength == 1, "normal mapping enabled");
            Check(parsedMaterial->emissionStrengthSpecified && parsedMaterial->emissionStrength == 0 &&
                ini.GetDoubleValue("Appearance", "Lit", -1) == 1 && ini.GetDoubleValue("Appearance", "Emissive", -1) == 0, "no self-lighting fallback");
        } else {
            for (const auto& texture : parsedMaterial->textures) Check(texture.empty(), "no material DDS dependency");
        }
        auto root = Files::ContentRoot::Open(dataRoot); Check(bool(root), "real physical fixture content capability");
        auto file = root->OpenFile(config.asset, 2 * 1024 * 1024); Check(bool(file), "same-handle packaged NIF open");
        auto content = file->ReadAll(2 * 1024 * 1024); Check(bool(content), "bounded real NIF read");
        Reader reader{*content};
        const auto line = content->find('\n'); Check(line != std::string::npos, "NIF header line");
        reader.position = line + 1;
        Check(reader.Read<uint32_t>() == 0x14020007 && reader.Read<uint8_t>() == 1 && reader.Read<uint32_t>() == 12, "SSE NIF version/endian/user");
        const auto count = reader.Read<uint32_t>(); Check(count == 4 && reader.Read<uint32_t>() == 100, "four SSE100 blocks");
        for (int index = 0; index < 3; ++index) reader.Slice(reader.Read<uint8_t>());
        Check(reader.Read<uint16_t>() == 4, "four static block types");
        const std::array<std::string, 4> expected{"NiNode", "BSTriShape", "BSLightingShaderProperty", "BSShaderTextureSet"};
        for (const auto& type : expected) Check(reader.Text() == type, "no particle/controller/behavior/collision block");
        for (uint16_t index = 0; index < 4; ++index) Check(reader.Read<uint16_t>() == index, "block type mapping");
        std::array<uint32_t, 4> sizes{}; for (auto& size : sizes) size = reader.Read<uint32_t>();
        const auto names = reader.Read<uint32_t>(); reader.Read<uint32_t>(); Check(names == 2, "two static node names");
        for (uint32_t index = 0; index < names; ++index) reader.Text();
        Check(reader.Read<uint32_t>() == 0, "no groups");
        std::array<std::string_view, 4> blocks{}; for (size_t index = 0; index < 4; ++index) blocks[index] = reader.Slice(sizes[index]);
        Check(reader.Read<uint32_t>() == 1 && reader.Read<int32_t>() == 0 && reader.position == content->size(), "exact single-root footer and full block sizes");
        Check(sizes[0] == 84 && At<uint32_t>(blocks[0], 4) == 0 && At<int32_t>(blocks[0], 8) == -1 && At<int32_t>(blocks[0], 68) == -1, "root has no extras/controller/collision");
        Check(At<uint32_t>(blocks[0], 72) == 1 && At<int32_t>(blocks[0], 76) == 1 && At<uint32_t>(blocks[0], 80) == 0, "root owns only statue shape");
        Check(At<uint32_t>(blocks[1], 4) == 0 && At<int32_t>(blocks[1], 8) == -1 && At<int32_t>(blocks[1], 68) == -1, "statue has no controller/collision");
        Check(At<int32_t>(blocks[1], 88) == -1 && At<int32_t>(blocks[1], 92) == 2 && At<int32_t>(blocks[1], 96) == -1, "statue skin/material/alpha refs valid");
        Check(sizes[2] == 100 && At<uint32_t>(blocks[2], 8) == 0 && At<int32_t>(blocks[2], 12) == -1 && At<uint32_t>(blocks[2], 40) == 3, "material controller and texture refs valid");
        Check(sizes[3] == 40 && At<uint32_t>(blocks[3], 0) == 9, "valid nine-slot empty texture set");
        for (size_t offset = 4; offset < sizes[3]; offset += 4) Check(At<uint32_t>(blocks[3], offset) == 0, "no native DDS dependency");
        const auto descriptor = At<uint64_t>(blocks[1], 100);
        const auto triangleCount = At<uint16_t>(blocks[1], 108), vertexCount = At<uint16_t>(blocks[1], 110);
        auto layout = Nif::Describe(descriptor); Check(bool(layout) && layout->fullPrecision && layout->stride == 28, "real production descriptor accepts explicit float32 data");
        Check(vertexCount == 32670 && triangleCount == 62544, "original statue vertex/triangle counts retained");
        const size_t vertexBytes = size_t(vertexCount) * layout->stride, indexBytes = size_t(triangleCount) * 6;
        Check(At<uint32_t>(blocks[1], 112) == vertexBytes + indexBytes && sizes[1] == 116 + vertexBytes + indexBytes + 4, "actual vertex/index payload dimensions");
        Check(At<uint32_t>(blocks[1], 116 + vertexBytes + indexBytes) == 0, "no particle vertex payload");
        Asset::MaterialSource material; material.name = "shape/0";
        const auto& input = *parsedMaterial;
        material.baseColor = {input.baseColor[0], input.baseColor[1], input.baseColor[2], input.opacity};
        material.baseColorTexture.path = input.textures[0];
        material.normalTexture.path = config.surface.textures[0];
        material.normalTexture.colorSpace = Asset::ColorSpace::Linear;
        material.metallic = config.surface.metallic;
        material.roughness = config.surface.roughness;
        material.ambientOcclusion = config.surface.occlusion;
        material.explicitMetallicRoughness = true;
        const auto vertexData = std::as_bytes(std::span(blocks[1].data() + 116, vertexBytes));
        const auto indexData = std::as_bytes(std::span(blocks[1].data() + 116 + vertexBytes, indexBytes));
        Nif::PackedShape shape{vertexData, indexData, descriptor, vertexCount, triangleCount, 0, 0, false, {}, "shape/0", material};
        Asset::Data decoded; decoded.source = {config.asset, "NIF", 1, 1, 0};
        auto appended = Nif::Append(decoded, shape);
        if (!appended) throw std::runtime_error(std::string("production NIF Append: ") + appended.error().message);
        auto normalized = Asset::Normalize(std::move(decoded));
        if (!normalized) throw std::runtime_error(std::string("production Normalize: ") + normalized.error().message);
        Check(normalized->vertices.size() == vertexCount && normalized->indices.size() == size_t(triangleCount) * 3, "real production geometry decoder retains complete statue");
        Check(bool(Asset::Validate(*normalized)), "all real positions/indices/normals/tangents valid");
        const auto surface = Integration::SurfaceConstants(material, config.surface);
        Check((surface.channelsAndFlags.w & 1u) == (pbr ? 0u : 1u) && surface.baseOpacity.w == 1, "actual surface packet uses requested shading and full coverage");
        Check((surface.channelsAndFlags.w & 6u) == 0, "actual packet is single-sided without vertex tint");
        Check(surface.emission.x == 0 && surface.emission.y == 0 && surface.emission.z == 0, "actual packet does not hide lighting with emission");
        if (pbr) Check(surface.parameters.x == 0 && std::abs(surface.parameters.y - .65f) < 1e-6f && surface.normalParameters.x == 1, "actual PBR surface factors");
        std::cout << "NIF_STATIC_STRUCTURE_AND_PRODUCTION_DECODE=PASS CHECKS=" << checks << " VERTICES=" << vertexCount << " TRIANGLES=" << triangleCount << " SHADING=" << (pbr ? "PBR" : "Unlit") << '\n';
        std::cout << "GAME_BSMODELDB_DEMAND_VB_LIFETIME_VALIDATED=0\nGAME_TEXTURE_LOADING_LIGHTING_FACING_VALIDATED=0\nOFFLINE_CONTENT_FIXTURE_ONLY=1\n";
        return 0;
    } catch (const std::exception& error) { std::cerr << "FAIL after " << checks << ": " << error.what() << '\n'; return 1; }
}
