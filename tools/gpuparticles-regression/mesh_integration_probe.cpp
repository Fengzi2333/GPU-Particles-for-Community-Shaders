// Reuse the existing real WARP stream-output harness, not its scenarios.
#define main mesh_leaf_render_main
#include "mesh_render_probe.cpp"
#undef main
#include "../../CommunityShaders/src/Features/GPUParticlesMeshLoader.h"
#include "../../CommunityShaders/src/Features/GPUParticlesMeshFiles.h"
#include "../../CommunityShaders/src/Features/GPUParticlesMeshDrawBindings.h"
#include <filesystem>
#include "../../CommunityShaders/src/Features/GPUParticlesMeshIntegrationMaterial.h"
#include "../../CommunityShaders/src/Features/GPUParticlesMeshObj.h"
namespace DX { inline void ThrowIfFailed(HRESULT result){hr(result);} }
// Naming is not under test in this standalone WARP executable; production resolves the canonical utility.
namespace Util { inline void SetResourceName(ID3D11DeviceChild*,const char*){} }
#include "../../CommunityShaders/src/Features/GPUParticlesMeshIntegrationPoint.h"
struct MaterialFixture {
    Config mesh;
    std::map<std::string,Surface> meshSurfaces;
    std::map<std::string,uint32_t> meshSurfaceAuthored,meshMaterialAuthored;
    std::map<std::string,GPUParticlesMaterial::Definition> meshMaterialInputs;
    MeshMaterialMap meshMaterials;
    std::optional<GPUParticlesMesh::Asset::MaterialSource> meshFallback;
    float litAmount=0;
};

static void require(bool value, const char* message) { ++assertions; if (!value) throw std::runtime_error(message); }
int main(int argc,char** argv) try {
    if (argc != 2) throw std::runtime_error("new evidence directory required");
    const std::filesystem::path directory = argv[1];
    const auto data = directory / "fixture-data";
    std::filesystem::create_directory(data);
    std::filesystem::create_directory(data / "meshes");
    std::ofstream(data / "meshes" / "asymmetric.mtl") << "newmtl smooth\nKd 0.2 0.4 0.6\nPm 0.7\nPr 0\n";
    std::ofstream(data / "meshes" / "asymmetric.obj") <<
        "mtllib asymmetric.mtl\nusemtl smooth\nv 0 0 0\nv 2 0 0\nv 0 3 0\nvt 0.2 0.3\nvt 0.8 0.3\nvt 0.2 0.9\nvn 0 0 1\nf 1/1/1 2/2/1 3/3/1\n";
    auto opened = GPUParticlesMesh::Files::ContentRoot::Open(data);
    require(opened.has_value(), "actual fixture root open");
    auto root = std::make_shared<GPUParticlesMesh::Files::ContentRoot>(std::move(*opened));
    std::array<std::shared_ptr<const GPUParticlesMesh::Asset::Data>,2> assets;
    auto parsed=Asset::ParseMtl("newmtl smooth\nKd 0.2 0.4 0.6\nPm 0.7\nPr 0\n","meshes/asymmetric.mtl");
    require(parsed.has_value() && parsed->size()==1,"production MTL Pr0 accepted");
    MaterialFixture authored;
    auto resolved=Integration::ResolveMaterial(parsed->front(),authored);
    auto materialPacket=Integration::SurfaceConstants(resolved,authored.mesh.surface);
    close(materialPacket.parameters.x,.7f);close(materialPacket.parameters.y,.04f);require((materialPacket.channelsAndFlags.w&1)==0,"default PBR ignores legacy Lit0");
    authored.mesh.surface.roughness=.8f;authored.meshSurfaceAuthored[""]=2;
    authored.meshSurfaces["smooth"].roughness=.3f;authored.meshSurfaceAuthored["smooth"]=2;
    resolved=Integration::ResolveMaterial(parsed->front(),authored);close(resolved.roughness,.3f);close(resolved.baseColor[0],.2f);
    auto emission=parsed->front();emission.emission={.2f,.3f,.4f};
    authored.meshMaterialInputs[""].emissionStrength=2;authored.meshMaterialInputs[""].emissionStrengthSpecified=true;authored.meshMaterialAuthored[""]=8;
    authored.meshMaterialInputs["smooth"].emissionStrength=3;authored.meshMaterialInputs["smooth"].emissionStrengthSpecified=true;authored.meshMaterialAuthored["smooth"]=8;
    resolved=Integration::ResolveMaterial(emission,authored);close(resolved.emission[0],.6f);close(resolved.emission[1],.9f);
    resolved.opacityTexture.channel=3;materialPacket=Integration::SurfaceConstants(resolved,authored.mesh.surface);require(((materialPacket.channelsAndFlags.w>>3)&3)==3,"NIF alpha opacity channel preserved");
    resolved.opacityTexture.channel=4;bool rejected=false;try{Integration::SurfaceConstants(resolved,authored.mesh.surface);}catch(const std::invalid_argument&){rejected=true;}require(rejected,"invalid source channel rejected");
    for(const char* key:{"BaseColorTexture","OpacityTexture","EmissionTexture"}) {
        for(const char* value:{"../bad.dds","C:\\bad.dds","\\\\server\\bad.dds"}) {
            auto guarded=Integration::ParseMaterial([&](const char* queried){return std::strcmp(queried,key)==0?value:nullptr;},[](const char*){});
            require(!guarded && guarded.error().code==Asset::ErrorCode::Path,"unsafe raw Mesh texture rejected before legacy parser");
        }
        auto empty=Integration::ParseMaterial([&](const char* queried){return std::strcmp(queried,key)==0?"  ":nullptr;},[](const char*){});
        require(empty.has_value(),"legitimate explicitly empty Mesh texture remains allowed");
    }
    Integration::PointCenterPlan pureMesh;pureMesh.Add(true,false,0,100,100);require(pureMesh.Count()==0,"pure Mesh allocates no center results");
    Integration::PointCenterPlan mixed;mixed.Add(false,true,0,17,117);mixed.Add(true,false,17,100,117);require(mixed.Count()==17,"mixed output is only the actual legacy prefix");
    Integration::PointCenterPlan oldOnly;oldOnly.Add(false,true,0,117,117);require(oldOnly.Count()==117,"no-Mesh original center coverage unchanged");
    Integration::PointCenterPlan badPrefix;badPrefix.Add(true,false,0,100,117);badPrefix.Add(false,true,100,17,117);require(badPrefix.Count()==UINT32_MAX,"unproven center prefix rejected");
    const std::array<uint32_t,2> flags{1,0};const std::array<uint32_t,1> slotPBR{1},slotUnlit{0};
    require(Integration::UsedPBRMaterials(slotPBR,2,[&](uint32_t index){return flags[index];}),"global Unlit with used slot PBR requests inputs");
    require(!Integration::UsedPBRMaterials(slotUnlit,2,[&](uint32_t index){return flags[index];}),"unused PBR slot does not request inputs");
    Integration::PointAllocationPlan allocation;require(allocation.Add(1,192)&&allocation.Add(32,48)&&allocation.candidateBytes==1728,"checked shared-input candidate plan");
    require(!allocation.Add(UINT32_MAX,64),"point candidate ByteWidth overflow rejected");
    D3D g;
    {
        Integration::PointLedger ledger(g.d.Get(),g.c.Get());ledger.Reserve(4);
        auto first=g.buffer(nullptr,192,D3D11_BIND_CONSTANT_BUFFER),second=g.buffer(nullptr,384,D3D11_BIND_CONSTANT_BUFFER);
        ledger.Replace(nullptr,first.Get(),192);require(ledger.Bytes()==192,"Mesh-only first input charged");
        ledger.Replace(first.Get(),second.Get(),384);require(ledger.Bytes()==576,"old/new input overlap charged until actual EVENT");
        g.c->Flush();for(unsigned attempt=0;attempt<2000&&ledger.Bytes()!=384;++attempt){ledger.Poll();Sleep(1);}
        require(ledger.Bytes()==384,"real nonblocking EVENT releases only retired point allocation");
        ledger.ReclassifyBaseline(second.Get());ledger.Poll();require(ledger.Bytes()==0,"baseline-required shared input not charged twice");
    }
    Particle particle{{0,0,0},.25f,{0,0,0},1,1,{1,1,1},0,{}};
    auto particles=g.srv(&particle,1,64); g.vs(0,particles.Get());
    unsigned slot=0; auto list=g.srv(&slot,1,4); g.vs(1,list.Get());
    Render render{}; for(auto& size:render.sizes)size={1,0,0,0}; for(auto& color:render.colors)color={1,1,1,1};
    auto renders=g.srv(&render,1,272);g.vs(2,renders.Get());
    Frame frame{};reinterpret_cast<unsigned*>(&frame.timing)[2]=7;for(auto& matrix:frame.matrix)for(int axis=0;axis<4;++axis)matrix[axis*5]=1;
    auto frameBuffer=g.buffer(&frame,sizeof(frame),D3D11_BIND_CONSTANT_BUFFER);g.cb(1,frameBuffer.Get());
    std::array<U,4> publication{U{1,1,7,41},U{41,1,7,1},U{1,1,41,1},U{7,41,1,0}};
    auto publicationBuffer=g.buffer(publication.data(),64,D3D11_BIND_CONSTANT_BUFFER);g.cb(4,publicationBuffer.Get());
    State state{{0,0,0,1},{0,0,0,1},{0,0,0},1};auto states=g.srv(&state,1,48);g.vs(14,states.Get());
    U draw{0,1,0,1};auto draws=g.srv(&draw,1,16);g.vs(15,draws.Get());
    std::array<unsigned,2> reference{0,0};auto refs=g.srv(reference.data(),1,8);g.vs(10,refs.Get());
    const auto shader=load((directory/"vs-sorted.bin").string());
    std::array<std::vector<Output>,2> results;
    for(unsigned flip=0;flip<2;++flip) {
        Config config;config.asset="meshes/asymmetric.obj";config.format=AssetFormat::OBJ;config.valid=true;config.flipV=flip!=0;
        MeshLoader loader;require(loader.Reset(1,root).has_value(),"loader reset");
        require(loader.Submit({1,0,config,{},{}}).has_value(),"owned request submit");
        require(loader.PumpGameThread().has_value(),"actual OBJ loader game-thread pump");
        require(loader.PumpRenderThread(g.d.Get(),g.c.Get()).has_value(),"actual loader render-thread pump");
        auto loaded=loader.Drain(1);require(loaded.size()==1 && loaded[0].asset!=nullptr,"actual normalized OBJ result");
        assets[flip]=loaded[0].asset;
        const auto& asset=*assets[flip];require(asset.indices.size()==3,"complete normalized triangle");
        const auto& imported=asset.materials[asset.triangleMaterials[0]];close(imported.roughness,0);close(imported.metallic,.7f);
        auto vertex=g.srv(asset.vertices.data(),static_cast<unsigned>(asset.vertices.size()),64);g.vs(11,vertex.Get());
        U triangle{asset.indices[0],asset.indices[1],asset.indices[2],asset.triangleMaterials[0]};auto triangles=g.srv(&triangle,1,16);g.vs(12,triangles.Get());
        const auto packet=BuildEmitterGpu(config,{0,0,0,1},0,1,0,0,0x100000001ull,7,41);
        close(packet.axisScale.w,0); // Loader owns FlipV; shader must not apply a second flip.
        auto configuration=g.srv(&packet,1,192);g.vs(13,configuration.Get());
        results[flip]=g.draw(shader,3,1);
        for(unsigned corner=0;corner<3;++corner) {
            const auto& expected=asset.vertices[asset.indices[corner]];const auto& output=results[flip][corner];
            close(output.uv[0],expected.uv[0]);close(output.uv[1],expected.uv[1]);close(output.tangent[3],expected.tangent[3]);
            float orthogonal=0,unit=0;for(unsigned axis=0;axis<3;++axis){close(output.normal[axis],expected.normal[axis]);orthogonal+=output.normal[axis]*output.tangent[axis];unit+=output.tangent[axis]*output.tangent[axis];}
            close(orthogonal,0);close(unit,1);
        }
    }
    for(unsigned corner=0;corner<3;++corner) {
        close(results[1][corner].uv[1],1-results[0][corner].uv[1]);
        close(results[1][corner].tangent[3],-results[0][corner].tangent[3]);
    }
    {
        MeshLoader overridden;Config config;config.asset="meshes/asymmetric.obj";config.format=AssetFormat::OBJ;config.valid=true;
        Asset::MaterialSource source;source.baseColor={.8f,.7f,.6f,1};source.metallic=.1f;source.roughness=.25f;source.explicitMetallicRoughness=true;
        require(overridden.Reset(1,root).has_value(),"override loader reset");require(overridden.Submit({1,0,config,{{"smooth",source}},{}}).has_value(),"stable-slot replacement submit");
        require(overridden.PumpGameThread().has_value(),"actual overridden OBJ import");auto result=overridden.Drain(1);require(result.size()==1&&result[0].asset!=nullptr,"actual overridden source result");
        const auto& asset=*result[0].asset;const auto& actual=asset.materials[asset.triangleMaterials[0]];close(actual.roughness,.25f);close(actual.metallic,.1f);close(actual.baseColor[0],.8f);
    }
    // Actual production draw-window guard: non-default topology, CBs, SRVs and rasterizer survive mutation.
    g.c->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_LINESTRIP);
    auto sentinel=g.buffer(publication.data(),64,D3D11_BIND_CONSTANT_BUFFER);auto* constant=sentinel.Get();g.c->PSSetConstantBuffers(8,1,&constant);
    g.c->VSSetShaderResources(15,1,draws.GetAddressOf());
    {
        GPUParticlesMesh::MainDrawBindings guard(g.c.Get());
        g.c->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        ID3D11Buffer* empty=nullptr;g.c->PSSetConstantBuffers(8,1,&empty);
        ID3D11ShaderResourceView* nullView=nullptr;g.c->VSSetShaderResources(15,1,&nullView);
    }
    D3D11_PRIMITIVE_TOPOLOGY topology{};g.c->IAGetPrimitiveTopology(&topology);require(topology==D3D11_PRIMITIVE_TOPOLOGY_LINESTRIP,"production topology restore");
    ComPtr<ID3D11Buffer> restored;g.c->PSGetConstantBuffers(8,1,&restored);require(restored.Get()==constant,"production PS b8 restore");
    ComPtr<ID3D11ShaderResourceView> restoredView;g.c->VSGetShaderResources(15,1,&restoredView);require(restoredView.Get()==draws.Get(),"production VS t15 restore");
    std::cout<<"MESH_INTEGRATION_LOADER_PACKET_VS=PASS assertions="<<assertions<<" FlipV-once/TBN/real-production-guard\n";
    return 0;
} catch(const std::exception& error) {std::cerr<<error.what()<<'\n';return 2;}
