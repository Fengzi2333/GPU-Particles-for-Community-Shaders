// The generated host retains all existing lifecycle assertions and extracts actual production bodies.
#define TRANSMITTANCE_INPUTS_PROBE
#define main lifecycle_probe_main
#include "particle_frame_inputs_host.cpp"
#undef main
#include <fstream>

static void WriteAsset() {
    std::filesystem::create_directories("Data/Volumes");
    std::array<unsigned char,144> bytes{};
    std::memcpy(bytes.data(),"GPVOL",5);
    auto set=[&](size_t at,const auto& value){std::memcpy(bytes.data()+at,&value,sizeof(value));};
    set(8,uint32_t(1));set(12,uint32_t(128));set(16,uint32_t(1));
    for(unsigned i=0;i<3;++i){set(24+4*i,uint32_t(2));set(36+4*i,int32_t(-2));}
    set(48,uint64_t(16));
    float matrix[16]{1,.5f,0,0, 0,1,0,0, 0,0,1,0, 0,0,0,1};
    std::memcpy(bytes.data()+56,matrix,sizeof(matrix));
    for(unsigned i=0;i<8;++i)set(128+2*i,uint16_t(0x3c00));
    std::ofstream f("Data/Volumes/inputs.vdb.gpvol",std::ios::binary);f.write((const char*)bytes.data(),bytes.size());
}
static std::vector<unsigned char> ReadBuffer(ID3D11ShaderResourceView* view) {
    Ptr<ID3D11Resource> resource;view->GetResource(&resource);
    Ptr<ID3D11Buffer> buffer;HR(resource.As(&buffer));D3D11_BUFFER_DESC desc{};buffer->GetDesc(&desc);
    Check(desc.Usage==D3D11_USAGE_DYNAMIC&&desc.CPUAccessFlags==D3D11_CPU_ACCESS_WRITE,"physical CPU uploads use DYNAMIC CPU-write");
    desc.Usage=D3D11_USAGE_STAGING;desc.CPUAccessFlags=D3D11_CPU_ACCESS_READ;desc.BindFlags=0;
    Ptr<ID3D11Buffer> staging;HR(globals::d3d::device->CreateBuffer(&desc,nullptr,&staging));
    globals::d3d::context->CopyResource(staging.get(),buffer.get());D3D11_MAPPED_SUBRESOURCE m{};
    HR(globals::d3d::context->Map(staging.get(),0,D3D11_MAP_READ,0,&m));
    std::vector<unsigned char> bytes(desc.ByteWidth);std::memcpy(bytes.data(),m.pData,bytes.size());
    globals::d3d::context->Unmap(staging.get(),0);return bytes;
}
static void PhysicalNumerics(const GPUParticles::PhysicalInputs& inputs) {
    Ptr<ID3DBlob> code,errors;auto hr=D3DCompileFromFile(L"physical-helper.hlsl",nullptr,D3D_COMPILE_STANDARD_FILE_INCLUDE,"main","cs_5_0",D3DCOMPILE_ENABLE_STRICTNESS,0,&code,&errors);
    if(errors)std::cout<<(const char*)errors->GetBufferPointer();HR(hr);
    Ptr<ID3D11ComputeShader> shader;HR(globals::d3d::device->CreateComputeShader(code->GetBufferPointer(),code->GetBufferSize(),nullptr,&shader));
    float4 zero{};auto output=MakeBuffer(&zero,16,1);auto* c=globals::d3d::context;
    ID3D11ShaderResourceView* views[]{inputs.materials.get(),inputs.assets.metadata.Get(),inputs.assets.density.Get()};c->CSSetShaderResources(1,3,views);
    D3D11_SAMPLER_DESC desc{};desc.Filter=D3D11_FILTER_MIN_MAG_MIP_LINEAR;desc.AddressU=desc.AddressV=desc.AddressW=D3D11_TEXTURE_ADDRESS_CLAMP;desc.MaxLOD=D3D11_FLOAT32_MAX;
    Ptr<ID3D11SamplerState> sampler;HR(globals::d3d::device->CreateSamplerState(&desc,&sampler));auto* raw=sampler.get();c->CSSetSamplers(1,1,&raw);
    auto* uav=output->uav.get();c->CSSetUnorderedAccessViews(0,1,&uav,nullptr);c->CSSetShader(shader.get(),nullptr,0);c->Dispatch(1,1,1);c->ClearState();
    D3D11_BUFFER_DESC bd{};output->resource->GetDesc(&bd);bd.Usage=D3D11_USAGE_STAGING;bd.CPUAccessFlags=D3D11_CPU_ACCESS_READ;bd.BindFlags=0;
    Ptr<ID3D11Buffer> staging;HR(globals::d3d::device->CreateBuffer(&bd,nullptr,&staging));c->CopyResource(staging.get(),output->resource.get());D3D11_MAPPED_SUBRESOURCE mapped{};HR(c->Map(staging.get(),0,D3D11_MAP_READ,0,&mapped));float4 got;std::memcpy(&got,mapped.pData,16);c->Unmap(staging.get(),0);
    Check(std::abs(got.x-std::log(2.f)*.4f/2.f)<1e-6f&&got.y==1&&std::abs(got.z-.5f)<1e-6f&&std::abs(got.w-.5f)<1e-6f,"real owner atlas/material SRVs execute shared affine/density/sigma helper against independent ln2*lifeAlpha/L oracle, no opacity factor");
    std::cout<<"PHYSICAL_DENSITY_WARP=PASS sigma="<<got.x<<" density="<<got.y<<" sourceUVW="<<got.z<<","<<got.w<<"\n";
}
static void ShadowMatrices() {
    Sun sun; ShadowNode node;node.runtime.sunShadowDirLight=&sun;globals::game::scene.shadowSceneNode[0]=&node;
    for(unsigned i=0;i<2;++i){DirectX::XMFLOAT4X4 matrix;DirectX::XMStoreFloat4x4(&matrix,DirectX::XMMatrixTranslation(float(i+1),2,3));sun.runtime.shadowmapDescriptors.values.push_back({matrix});}
    D3D11_BUFFER_DESC desc{};desc.ByteWidth=272;desc.StructureByteStride=272;desc.BindFlags=D3D11_BIND_SHADER_RESOURCE;desc.MiscFlags=D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;desc.Usage=D3D11_USAGE_DYNAMIC;desc.CPUAccessFlags=D3D11_CPU_ACCESS_WRITE;
    Buffer buffer;HR(globals::d3d::device->CreateBuffer(&desc,nullptr,&buffer.resource));HR(globals::d3d::device->CreateShaderResourceView(buffer.resource.get(),nullptr,&buffer.srv));
    Deferred d;d.directionalShadowLights=&buffer;Next();d.CopyShadowLightData();Deferred::ShadowMatrixSnapshot a,b;
    Check(d.QueryShadowMatrices(globals::state->frameCount,a)&&a.cascadeCount==2,"actual two-cascade producer publishes CPU snapshot");
    auto bytes=ReadBuffer(buffer.srv.get());Check(bytes.size()==sizeof(a.data)&&std::memcmp(bytes.data(),&a.data,bytes.size())==0,"CPU shadow snapshot equals actual GPU upload bytes");
    Check(a.data.ShadowProj[0]._41==1&&a.data.ShadowProj[1]._41==2&&a.data.EndSplitDistances.y==40,"matrix/split independent source oracle");
    sun.runtime.shadowmapDescriptors.values.resize(1);d.CopyShadowLightData();Check(!d.QueryShadowMatrices(globals::state->frameCount,b),"single descriptor cannot invent second valid cascade");
    sun.runtime.shadowmapDescriptors.values.push_back(sun.runtime.shadowmapDescriptors.values[0]);d.CopyShadowLightData();Check(d.QueryShadowMatrices(globals::state->frameCount,b)&&b.generation>a.generation,"successful replacement producer has new identity");
    auto dynamic=buffer.resource;desc.Usage=D3D11_USAGE_DEFAULT;desc.CPUAccessFlags=0;buffer.resource=nullptr;HR(globals::d3d::device->CreateBuffer(&desc,nullptr,&buffer.resource));
    bool threw=false;try{d.CopyShadowLightData();}catch(...){threw=true;}Check(threw&&!d.QueryShadowMatrices(globals::state->frameCount,b),"actual failed Map revokes previous same-frame shadow snapshot");
    buffer.resource=dynamic;d.CopyShadowLightData();Check(d.QueryShadowMatrices(globals::state->frameCount,b),"producer recovers after actual upload failure");
    Util::interior=true;Check(!d.QueryShadowMatrices(globals::state->frameCount,b),"interior query rejected");Util::interior=false;
    node.runtime.sunShadowDirLight=nullptr;Check(!d.QueryShadowMatrices(globals::state->frameCount,b),"no-current-sun query rejected");d.CopyShadowLightData();node.runtime.sunShadowDirLight=&sun;Check(!d.QueryShadowMatrices(globals::state->frameCount,b),"failed no-sun producer cannot revive old snapshot");
    d.CopyShadowLightData();Next();Check(!d.QueryShadowMatrices(globals::state->frameCount,b),"stale frame rejected");d.CopyShadowLightData();d.ResetSnapshotForFixture();Check(!d.QueryShadowMatrices(globals::state->frameCount,b),"actual SetupResources invalidation rejects same-frame old matrix identity");
    globals::d3d::context->ClearState();globals::game::scene.shadowSceneNode[0]=nullptr;
    std::cout<<"SHADOW_MATRIX_INPUTS=PASS: actual producer/Map/Unmap bytes, two-vs-one descriptors, failure/no-sun/interior/stale/reset/generation\n";
}
// Controlled identity-only fixture: install a newly published core identity without dispatch.
// Real engine same-frame gate is never reopened (Production() separately executes that contract).
static void PublishIdentityFixture(GPUParticles& p) {
    GPUParticlesFrame::Lifecycle fresh;fresh.TryBegin(globals::state->frameCount,GPUParticlesFrame::Phase::Early);
    while(fresh.Generation()<=p.frameLifecycle.Generation())fresh.Invalidate();
    fresh.Publish(globals::state->frameCount,false);p.frameLifecycle=fresh;
}
int main() {
    try {
        Ptr<ID3D11Device> device; Ptr<ID3D11DeviceContext> context;
        HR(D3D11CreateDevice(nullptr,D3D_DRIVER_TYPE_WARP,nullptr,D3D11_CREATE_DEVICE_DEBUG,nullptr,0,D3D11_SDK_VERSION,&device,nullptr,&context));
        globals::d3d::device=device.get(); globals::d3d::context=context.get();
        Production(); context->ClearState();
        ShadowMatrices();
        WriteAsset();
        GPUParticles p;Init(p);Next();p.emitters[0].volume=true;p.emitters[0].material.opticalDepth=.69314718f;p.emitters[0].material.opacity=.37f;
        globals::game::renderer->lifecycle_probe_main=false;globals::menu->IsEnabled=false;
        auto* renderer=globals::game::renderer;globals::game::renderer=nullptr;
        p.EarlyPrepass();globals::game::renderer=renderer;GPUParticles::PhysicalInputs a,b;
        Check(Ready(p,true),"Early core must publish without Draw");
        Check(p.QueryPhysicalInputs(globals::state->frameCount,a),"Early alone must publish density/material inputs without Draw");
        Check(p.QueryPhysicalInputs(globals::state->frameCount,b)&&a.assets.density.Get()==b.assets.density.Get()&&a.materials.get()==b.materials.get(),"two consumers share the same atlas/material upload");
        PhysicalNumerics(a);
        auto physical=ReadBuffer(a.materials.get());Check(physical.size()==272,"272-byte material layout unchanged");
        GPUParticles::EmitterRenderData material{};std::memcpy(&material,physical.data(),sizeof(material));
        Check(material.sizeKeys[0].x==2&&material.sizeKeys[3].x==8&&material.colorKeys[0].w==.4f&&material.materialBaseOpacity.w==.37f&&material.materialParams.x==.69314718f,"uploaded production material bytes match independent emitter oracle");
        Check(material.lightParams.x==0&&material.lightParams.y==0,"Early has no invented late light availability");
        auto metadata=ReadBuffer(a.assets.metadata.Get());GPUParticlesVolume::Metadata m{};std::memcpy(&m,metadata.data(),sizeof(m));
        Check(m.slots.x==0&&m.slots.y==8&&m.slots.z==0&&m.dimensions.x==2&&m.normalizedWorldToUVW._12!=0,"actual metadata upload preserves slots, negative-index sheared source");
        // A late consumer must use the published physical generation, not silently reconstruct another one.
        p.settings.Scale=7;p.emitters[0].material.opacity=.91f;
        ParticleLighting::Frame late;late.directionalShadow.available=true;p.UploadEmitterRenderData(late);
        p.settings.Scale=2;p.emitters[0].material.opacity=.37f;
        auto displayed=ReadBuffer(p.emitterRenderDataBuffer->SRV());
        std::fill(displayed.begin()+192,displayed.begin()+208,static_cast<unsigned char>(0));
        Check(physical==displayed,"late supplements only lightParams; physical material bytes identical");
        auto gen=a.materialGeneration;p.EarlyPrepass();Check(p.QueryPhysicalInputs(a.frame,b)&&b.materialGeneration==gen,"repeated Early prepares once");
        std::filesystem::rename("Data/Volumes/inputs.vdb.gpvol","Data/Volumes/inputs.cached");
        Next();p.EarlyPrepass();Check(p.QueryPhysicalInputs(globals::state->frameCount,b)&&b.assets.density.Get()==a.assets.density.Get(),"next frame cached asset is not reread");
        Check(!p.IsPhysicalInputsCurrent(a),"held prior frame rejected");
        auto sims=globals::profiler->simulates;Next();StructuredBuffer::fail=true;p.EarlyPrepass();StructuredBuffer::fail=false;
        Check(Ready(p,true)&&!p.QueryPhysicalInputs(globals::state->frameCount,b)&&!b.materials&&!b.assets.density&&globals::profiler->simulates==sims+1,"consumer upload failure preserves successful core publication and once simulation");
        p.UploadEmitterRenderData(late);Check(p.emitterRenderDataBuffer&&p.emitterRenderDataBuffer->SRV(),"failed physical preparation retains actual late material upload fallback");
        p.renderPS=true;globals::game::renderer->lifecycle_probe_main=true;
        p.drawGate.CaptureViewport({0,0,512,512,0,1},globals::state->frameCount);auto visits=p.drawVisits;
        p.DrawForPostProcess(RE::MainTarget);Check(Ready(p,true)&&globals::profiler->simulates==sims+1&&p.drawVisits==visits+1,"sprite admission survives failed physical preparation without resimulation");
        Next();p.EarlyPrepass();Check(p.QueryPhysicalInputs(globals::state->frameCount,b),"consumer recovers next frame without asset reread");
        a=b;p.LoadEmitters(true);p.volumeRenderer.ResetAssets();Check(!p.IsPhysicalInputsCurrent(a)&&a.assets.density,"reload revokes held identity but retains COM lifetime");
        Next();p.EarlyPrepass();Check(Ready(p,true)&&!p.QueryPhysicalInputs(globals::state->frameCount,b),"missing asset disables physical consumer, not core");
        WriteAsset();Next();p.EarlyPrepass();Check(!p.QueryPhysicalInputs(globals::state->frameCount,b),"failed asset load is cached, no per-frame retry");
        p.LoadEmitters(true);p.volumeRenderer.ResetAssets();Next();p.EarlyPrepass();Check(p.QueryPhysicalInputs(globals::state->frameCount,b)&&b.assets.generation!=a.assets.generation,"explicit reload starts new asset generation");
        a=b;p.volumeRenderer={};p.physicalMaterialBuffer.reset();p.physicalMaterialCapacity=0;p.CreateParticleBuffer();
        Check(!p.IsPhysicalInputsCurrent(a),"device reset owner ABA rejected in same frame by core generation");
        // Controlled publication of a newly rebuilt pool, without dispatching again, exposes same-frame ABA.
        PublishIdentityFixture(p);p.PreparePhysicalInputs();
        Check(p.QueryPhysicalInputs(globals::state->frameCount,b)&&!p.IsPhysicalInputsCurrent(a),"same-frame new owner does not revive old identity");
        a=b;p.volumeRenderer={};p.CreateParticleBuffer();PublishIdentityFixture(p);p.PreparePhysicalInputs();
        Check(p.QueryPhysicalInputs(globals::state->frameCount,b)&&a.assets.generation==b.assets.generation&&a.particleGeneration!=b.particleGeneration&&!p.IsPhysicalInputsCurrent(a),"same-frame equal asset generation ABA rejects old identity");
        Next();p.EarlyPrepass();Check(p.QueryPhysicalInputs(globals::state->frameCount,b)&&b.particleGeneration!=a.particleGeneration&&!p.IsPhysicalInputsCurrent(a),"new device generation cannot revive old held snapshot");
        Next();GPUParticles lateOnly;Init(lateOnly);lateOnly.emitters[0].volume=true;lateOnly.Draw();
        Check(Ready(lateOnly)&&!Ready(lateOnly,true)&&!lateOnly.QueryPhysicalInputs(globals::state->frameCount,b),"LateFallback cannot publish Early physical inputs");
        std::cout<<"TRANSMITTANCE_INPUTS=PASS: extracted Early/Prepare/Build/Upload/Query, WARP material/metadata bytes, shared atlas, once-load/failure cache/reload/reset ABA, consumer failure keeps core and sprite admission\n";
        return 0;
    } catch(const std::exception& e) { std::cout << "FAIL: " << e.what() << '\n'; return 1; }
}
