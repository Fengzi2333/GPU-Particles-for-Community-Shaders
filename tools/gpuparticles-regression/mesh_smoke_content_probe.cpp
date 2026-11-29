// Validates the shipped smoke-test content using production Mesh parsing/import code.
// No SKSE task, NIF Demand, GPU draw, or game-runtime claim.
#include "../../CommunityShaders/src/Features/GPUParticlesMeshLoader.h"
#include "../../CommunityShaders/src/Features/GPUParticlesMeshFiles.h"
#include "../../CommunityShaders/src/Features/GPUParticlesMeshIntegrationMaterial.h"
#include <ClibUtil/detail/SimpleIni.h>
#include <iostream>
#include <map>
#include <optional>
#include <stdexcept>

namespace
{
using namespace GPUParticlesMesh;
int assertions = 0;
void Check(bool condition, const char* message)
{
    ++assertions;
    if (!condition) throw std::runtime_error(message);
}
bool Near(float value, float expected) { return std::abs(value - expected) < 1e-5f; }
struct MaterialInputs
{
    Config mesh;
    std::map<std::string, Surface> meshSurfaces;
    std::map<std::string, uint32_t> meshSurfaceAuthored, meshMaterialAuthored;
    std::map<std::string, GPUParticlesMaterial::Definition> meshMaterialInputs;
    MeshMaterialMap meshMaterials;
    std::optional<Asset::MaterialSource> meshFallback;
};

void TestPreset(const std::filesystem::path& dataRoot, const char* filename, Shading expected)
{
    CSimpleIniA ini;
    ini.SetUnicode();
    const auto path = dataRoot / "SKSE/Plugins/GPUParticles/Emitters" / filename;
    Check(ini.LoadFile(path.string().c_str()) >= 0, "SimpleIni reads complete preset");
    const auto get = [&](const char* section, const char* key) { return ini.GetValue(section, key); };
    const auto same = [&](const char* section, const char* key, const char* value) {
        const char* actual = get(section, key);
        return actual && std::string_view(actual) == value;
    };
    Check(same("Emitter", "Name", "Mesh_Smoke_Test"), "stable emitter identity");
    Check(same("Emitter", "RenderMode", "Mesh"), "explicit Mesh mode");
    Check(same("Emitter", "BlendMode", "Premultiplied") && same("Emitter", "DepthTest", "On"), "sorted depth-tested path");
    Check(ini.GetLongValue("Emitter", "MaxParticles", -1) == 32, "bounded quota32");
    Check(ini.GetDoubleValue("Emission", "SpawnRate", -1) == 2 && ini.GetDoubleValue("Emission", "SpawnRateDistance", -1) == 0, "time-only rate2");
    Check(ini.GetDoubleValue("Life", "LifeMin", -1) == 6 && ini.GetDoubleValue("Life", "LifeMax", -1) == 6, "fixed lifetime6");
    Check(ini.GetLongValue("Burst", "Count", -1) == 0, "no accidental automatic/manual bursts");
    for (const char* key : {"Size0", "Size1", "Size2", "Size3"})
        Check(ini.GetDoubleValue("Appearance", key, -1) == 16, "authored size16");
    GPUParticlesMaterial::ColorCurve curve{};
    GPUParticlesMaterial::LoadColorCurve([&](const char* key) { return get("Appearance", key); }, curve,
        [](const char* key) { throw std::runtime_error(std::string("color warning: ") + key); });
    for (size_t index = 0; index < curve.size(); ++index)
        Check(Near(curve[index][0], 1) && Near(curve[index][1], 1) && Near(curve[index][2], 1) &&
            Near(curve[index][3], index == 3 ? 0.0f : 1.0f), "white tint preserves material colors, fade once");

    const auto warning = [](const char* section, const char* key, const std::string& message) {
        throw std::runtime_error(std::string(section) + "/" + key + ": " + message);
    };
    const auto config = Parse(get, warning);
    Check(config.valid && config.format == AssetFormat::OBJ && Paths::SafeRelative(config.asset), "safe supported OBJ reference");
    Check(config.surface.shading == expected, "preset body shading matches declared test");
    Check(!config.surface.doubleSided && !config.surface.vertexColor && !config.flipV, "real outward faces without color/UV fallback");
    Check(Near(config.axisScale.x, 1) && Near(config.axisScale.y, .7f) && Near(config.axisScale.z, 1.3f), "nonuniform scale preserved");
    Check(Near(config.angularDegreesMin.x, 27) && Near(config.angularDegreesMin.y, 41) && Near(config.angularDegreesMin.z, 63), "three-axis angular velocity");
    Check(config.rotationSpace == RotationSpace::Local && config.orientationUpdate == GPUParticlesCross::UpdateMode::AtSpawn, "birth frame and local rotation");

    MaterialInputs emitter;
    emitter.mesh = config;
    emitter.meshSurfaceAuthored[""] = 0; // No PBR scalar or texture overrides authored here.
    const auto parseMaterial = [&](const char* section) {
        auto parsed = Integration::ParseMaterial([&](const char* key) { return get(section, key); },
            [](const char* key) { throw std::runtime_error(std::string("material warning: ") + key); });
        if (!parsed) throw std::runtime_error(parsed.error().message);
        return *parsed;
    };
    Check(!get("MeshMaterial", "BaseColor") && !get("MeshMaterial", "BaseColorTexture"), "no global color replacement hiding material slots");
    emitter.meshMaterialInputs[""] = parseMaterial("MeshMaterial");
    emitter.meshMaterialAuthored[""] = 2u | 4u | 8u; // Opacity / EmissionColor / EmissionStrength.
    const auto tip = ParseSurface([&](const char* key) { return get("MeshMaterial:orange_tip", key); },
        [](const char* key, const char* message) { throw std::runtime_error(std::string(key) + ": " + message); }, config.surface);
    Check(tip.shading == Shading::Unlit, "orange tip remains independent Unlit reference");
    emitter.meshSurfaces["orange_tip"] = tip;
    emitter.meshSurfaceAuthored["orange_tip"] = 0;
    emitter.meshMaterialInputs["orange_tip"] = parseMaterial("MeshMaterial:orange_tip");
    emitter.meshMaterialAuthored["orange_tip"] = 0;

    auto capability = Files::ContentRoot::Open(dataRoot);
    Check(bool(capability), "physical Data root opened");
    auto root = std::make_shared<Files::ContentRoot>(std::move(*capability));
    MeshLoader loader;
    Check(bool(loader.Reset(1, root)), "production Loader reset");
    Check(bool(loader.Submit({1, 0, config, {}, {}})), "production Loader accepted request");
    Check(bool(loader.PumpGameThread()), "production OBJ/MTL import");
    auto output = loader.Drain(1);
    Check(output.size() == 1, "one imported result");
    if (output[0].error) throw std::runtime_error(output[0].error->message);
    Check(bool(output[0].asset), "actual normalized asset ready");
    const auto& asset = *output[0].asset;
    Check(bool(Asset::Validate(asset)), "production asset/TBN validation");
    Check(asset.indices.size() == 24 && asset.vertices.size() == 24 && asset.submeshes.size() == 2, "eight hard-edged triangles/two submeshes");
    Check(asset.materials.size() == 3, "implicit white slot plus two named materials");
    Check(Near(asset.bounds.minimum[2], -1) && Near(asset.bounds.maximum[2], 1.5f), "authored Z bounds/pivot preserved");
    size_t cyan = 0, orange = 0;
    for (const auto& submesh : asset.submeshes) {
        const auto& material = asset.materials.at(submesh.materialSlot);
        const auto resolved = Integration::ResolveMaterial(material, emitter);
        const auto authored = emitter.meshSurfaces.contains(material.name) ? tip : config.surface;
        const auto packet = Integration::SurfaceConstants(resolved, authored);
        Check(submesh.indexCount == 12, "four triangles per named part");
        Check(packet.emission.x == 0 && packet.emission.y == 0 && packet.emission.z == 0, "no emission masking lighting");
        if (material.name == "cyan_body") {
            ++cyan;
            Check(Near(packet.baseOpacity.x, .06f) && Near(packet.baseOpacity.y, .65f) && Near(packet.baseOpacity.z, .85f), "cyan MTL color survives real material resolution");
            Check(Near(packet.parameters.x, .85f) && Near(packet.parameters.y, .22f), "metallic and roughness survive import");
            Check((packet.channelsAndFlags.w & 1u) == (expected == Shading::Unlit ? 1u : 0u), "body packet uses intended shading");
        } else {
            Check(material.name == "orange_tip", "no unexpected material part");
            ++orange;
            Check(Near(packet.baseOpacity.x, 1) && Near(packet.baseOpacity.y, .28f) && Near(packet.baseOpacity.z, .035f), "orange MTL color preserved");
            Check((packet.channelsAndFlags.w & 1u) != 0, "tip packet remains Unlit in both presets");
        }
    }
    Check(cyan == 1 && orange == 1, "both material parts actually used");
    for (size_t index = 0; index < asset.indices.size(); index += 3) {
        const auto a = asset.vertices.at(asset.indices[index]).position;
        const auto b = asset.vertices.at(asset.indices[index + 1]).position;
        const auto c = asset.vertices.at(asset.indices[index + 2]).position;
        const auto normal = Asset::Detail::Cross(Asset::Detail::Sub(b, a), Asset::Detail::Sub(c, a));
        const Asset::Float3 center{(a[0] + b[0] + c[0]) / 3, (a[1] + b[1] + c[1]) / 3, (a[2] + b[2] + c[2]) / 3};
        Check(Asset::Detail::Dot(normal, center) > 0, "closed crystal has outward winding");
    }
    for (const auto& material : asset.materials)
        for (const auto* texture : {&material.baseColorTexture, &material.opacityTexture, &material.emissionTexture,
            &material.normalTexture, &material.metallicTexture, &material.roughnessTexture, &material.ambientOcclusionTexture})
            Check(texture->path.empty(), "no missing or unshipped texture dependency");
    Check(loader.Usage().imports == 1 && loader.Usage().retainedBufferBytes == 0, "one OBJ import, no engine buffer lease");
    std::cout << "PRESET=" << filename << " VERTICES=" << asset.vertices.size() << " TRIANGLES=8 SUBMESHES=2 QUOTA=32 TRIANGLE_BOUND=256\n";
}
} // namespace

int main(int argc, char** argv)
{
    try {
        Check(argc == 2, "explicit Data root argument required");
        const std::filesystem::path dataRoot = argv[1];
        TestPreset(dataRoot, "000_mesh_smoke_test.ini", GPUParticlesMesh::Shading::Unlit);
        TestPreset(dataRoot, "000_mesh_smoke_test.ini.pbr-example", GPUParticlesMesh::Shading::PBR);
        std::cout << "ASSERTIONS=" << assertions << "\nPRODUCTION_MESH_PARSERS_AND_OBJ_LOADER=PASS\nGAME_GPU_NIF_VALIDATED=0\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAIL after " << assertions << ": " << error.what() << '\n';
        return 1;
    }
}
