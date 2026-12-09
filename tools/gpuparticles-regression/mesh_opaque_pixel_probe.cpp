// Test-only WARP fixture. Buffer layouts / production VS bindings and D3D helpers
// are adapted from mesh_facing_probe.cpp; runner freezes that exact provenance.
// The private-depth/blend states here are explicit FIXTURES, not engine Draw execution.
#define NOMINMAX
#include <d3d11.h>
#include <d3d11sdklayers.h>
#include <d3dcompiler.h>
#include <wrl/client.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <map>
#include <stdexcept>
#include <string>
#include <vector>

using Microsoft::WRL::ComPtr;
namespace
{
constexpr unsigned Width=16, Height=16, SimulationFrame=7, RenderFrame=700;
struct Float4 { float x{},y{},z{},w{}; };
struct UInt4 { unsigned x{},y{},z{},w{}; };
struct Vector { float x{},y{},z{}; };
struct Particle { Vector position; float life; Vector velocity; float maxLife; float size; Vector color; unsigned emitter; float padding[3]; };
struct Vertex { Vector position,normal; float uv[2]; Float4 tangent,color; };
struct Frame { float deltaTime{},time{}; unsigned index{},flags{}; Float4 camera,debug; float view[16]{},projection[16]{},viewProjection[16]{},inverseView[16]{}; };
struct Render { Float4 sizes[4],colors[4],position,soft; UInt4 slots; Float4 uv,light,base,emission,parameters; UInt4 textures; };
struct MeshEmitter { UInt4 mode,states; Float4 scale,offset,orientation,initial,randomMin,randomMax,angularMin,angularMax,velocity; UInt4 publication,instanceIdentity; };
struct MeshState { Float4 base,rotation; Vector angular; unsigned valid; };
struct Surface { Float4 base,emission,parameters,normal; UInt4 textures0,textures1,channels; };
struct Fixture { Float4 world,camera,view,tint,vertex; UInt4 flags; };
struct Fog { Float4 parameters,nearColor,farColor; UInt4 publication; };
using Image=std::vector<Float4>;
static_assert(sizeof(Particle)==64 && sizeof(Vertex)==64 && sizeof(Frame)==304 && sizeof(Render)==272);
static_assert(sizeof(MeshEmitter)==208 && sizeof(MeshState)==48 && sizeof(Surface)==112 && sizeof(Fixture)==96 && sizeof(Fog)==64);
static_assert(offsetof(Render,base)==208 && offsetof(Surface,channels)==96 && offsetof(Fog,publication)==48);

unsigned assertions=0,failures=0,alphaFailures=0,nearestFailures=0,depthFailures=0,legacyFailures=0,draws=0,images=0;
void Check(bool condition,const std::string& label,const char* category="general")
{
    ++assertions;
    if (condition) return;
    ++failures;
    if (std::string(category)=="alpha") ++alphaFailures;
    if (std::string(category)=="nearest") ++nearestFailures;
    if (std::string(category)=="depth") ++depthFailures;
    if (std::string(category)=="legacy") ++legacyFailures;
    if (failures<150) std::cerr << "FAIL [" << category << "] " << label << '\n';
}
void HResult(HRESULT result,const char* operation)
{
    if (FAILED(result)) throw std::runtime_error(std::string(operation)+" HRESULT="+std::to_string(static_cast<unsigned>(result)));
}
std::vector<char> Load(const std::string& path)
{
    std::ifstream file(path,std::ios::binary);
    std::vector<char> bytes((std::istreambuf_iterator<char>(file)),{});
    if (bytes.empty()) throw std::runtime_error("Missing input: "+path);
    return bytes;
}
bool Near(float a,double b) { return std::isfinite(a) && std::abs(double(a)-b)<3e-5+8e-4*std::abs(b); }
float Saturate(float x) { return std::clamp(x,0.f,1.f); }
Float4 Multiply(Float4 a,float x) { return {a.x*x,a.y*x,a.z*x,a.w*x}; }
Float4 Lerp(Float4 a,Float4 b,float t) { return {a.x+(b.x-a.x)*t,a.y+(b.y-a.y)*t,a.z+(b.z-a.z)*t,a.w+(b.w-a.w)*t}; }

struct Reflection
{
    ComPtr<ID3D11ShaderReflection> shader;
    struct Field { unsigned slot,offset,size; };
    explicit Reflection(const std::vector<char>& bytes) { HResult(D3DReflect(bytes.data(),bytes.size(),IID_PPV_ARGS(&shader)),"Reflect production shader"); }
    bool Binding(const char* name,unsigned* slot=nullptr)
    {
        D3D11_SHADER_INPUT_BIND_DESC binding{};
        const bool found=SUCCEEDED(shader->GetResourceBindingDescByName(name,&binding));
        if (found && slot) *slot=binding.BindPoint;
        return found;
    }
    Field Find(const char* name,const char* member=nullptr)
    {
        D3D11_SHADER_DESC description{}; HResult(shader->GetDesc(&description),"Get shader description");
        for (unsigned i=0;i<description.ConstantBuffers;++i) {
            auto* buffer=shader->GetConstantBufferByIndex(i); D3D11_SHADER_BUFFER_DESC bd{}; HResult(buffer->GetDesc(&bd),"Get buffer description");
            D3D11_SHADER_INPUT_BIND_DESC binding{}; HResult(shader->GetResourceBindingDescByName(bd.Name,&binding),"Get buffer slot");
            for (unsigned j=0;j<bd.Variables;++j) {
                auto* variable=buffer->GetVariableByIndex(j); D3D11_SHADER_VARIABLE_DESC vd{}; HResult(variable->GetDesc(&vd),"Get variable description");
                if (std::string(vd.Name).find(name)==std::string::npos) continue;
                unsigned offset=vd.StartOffset,size=vd.Size;
                if (member) {
                    auto* type=variable->GetType()->GetMemberTypeByName(member); D3D11_SHADER_TYPE_DESC md{};
                    HResult(type->GetDesc(&md),"Get member offset"); offset+=md.Offset; size=4;
                }
                return {binding.BindPoint,offset,size};
            }
        }
        throw std::runtime_error(std::string("Missing reflected variable: ")+name+(member?member:""));
    }
    void Dump(const std::string& path)
    {
        std::ofstream output(path); output << "resource,slot,type\n";
        D3D11_SHADER_DESC description{}; HResult(shader->GetDesc(&description),"Get reflection description");
        for (unsigned i=0;i<description.BoundResources;++i) {
            D3D11_SHADER_INPUT_BIND_DESC b{}; HResult(shader->GetResourceBindingDesc(i,&b),"Get binding"); output << b.Name << ',' << b.BindPoint << ',' << b.Type << '\n';
        }
    }
};

struct Device
{
    ComPtr<ID3D11Device> device; ComPtr<ID3D11DeviceContext> context; ComPtr<ID3D11InfoQueue> queue;
    ComPtr<ID3D11Texture2D> target,readback,depth,depthReadback;
    ComPtr<ID3D11RenderTargetView> targetView;
    ComPtr<ID3D11DepthStencilView> depthView,readOnlyDepthView;
    ComPtr<ID3D11ShaderResourceView> sceneDepth;
    ComPtr<ID3D11DepthStencilState> depthWrite,depthRead,depthOff;
    std::array<ComPtr<ID3D11BlendState>,3> blends;
    std::array<ComPtr<ID3D11VertexShader>,2> fixtureVertex;
    ComPtr<ID3D11VertexShader> realVertex;
    ComPtr<ID3D11PixelShader> opaquePixel;
    std::array<std::array<ComPtr<ID3D11PixelShader>,2>,8> transparentPixel;
    std::array<std::vector<unsigned>,14> constantData;
    std::array<ComPtr<ID3D11Buffer>,14> constantBuffers;
    std::ofstream pixels,pixelBinary;
    bool zeroDepthWrites;
    std::string directory;

    Device(const std::string& source,const std::string& output,bool zeroWrites):zeroDepthWrites(zeroWrites),directory(output)
    {
        const D3D_FEATURE_LEVEL requested[]{D3D_FEATURE_LEVEL_11_0}; D3D_FEATURE_LEVEL actual{};
        HResult(D3D11CreateDevice(nullptr,D3D_DRIVER_TYPE_WARP,nullptr,D3D11_CREATE_DEVICE_DEBUG,requested,1,D3D11_SDK_VERSION,&device,&actual,&context),"Create REQUIRED WARP debug device");
        HResult(device.As(&queue),"Get required D3D11 debug queue");
        HResult(queue->SetMessageCountLimit(10000),"Keep complete D3D diagnostic evidence");
        std::cout << "DEVICE=WARP DEBUG=1 feature_level=" << unsigned(actual) << " depth_state=fixture NOT engine Draw\n";
        auto makeVertex=[&](const std::string& path,ComPtr<ID3D11VertexShader>& result) { auto bytes=Load(path); HResult(device->CreateVertexShader(bytes.data(),bytes.size(),nullptr,&result),"Create vertex shader"); };
        auto makePixel=[&](const std::string& path,ComPtr<ID3D11PixelShader>& result) { auto bytes=Load(path); HResult(device->CreatePixelShader(bytes.data(),bytes.size(),nullptr,&result),"Create pixel shader"); };
        makeVertex(source+"/fixture-vs.bin",fixtureVertex[0]); makeVertex(source+"/fixture-ribbon-vs.bin",fixtureVertex[1]); makeVertex(source+"/mesh-vs.bin",realVertex);
        makePixel(source+"/opaque-ps.bin",opaquePixel);
        for (unsigned v=0;v<8;++v) {
            makePixel(source+"/baseline-"+std::to_string(v)+".bin",transparentPixel[v][0]);
            if (v & 1) transparentPixel[v][1]=transparentPixel[v-1][1];
            else makePixel(source+"/current-"+std::to_string(v)+".bin",transparentPixel[v][1]);
        }
        D3D11_TEXTURE2D_DESC td{}; td.Width=Width; td.Height=Height; td.MipLevels=td.ArraySize=1; td.SampleDesc.Count=1;
        td.Format=DXGI_FORMAT_R32G32B32A32_FLOAT; td.BindFlags=D3D11_BIND_RENDER_TARGET;
        HResult(device->CreateTexture2D(&td,nullptr,&target),"Create target"); HResult(device->CreateRenderTargetView(target.Get(),nullptr,&targetView),"Create RTV");
        td.BindFlags=0; td.Usage=D3D11_USAGE_STAGING; td.CPUAccessFlags=D3D11_CPU_ACCESS_READ; HResult(device->CreateTexture2D(&td,nullptr,&readback),"Create color readback");
        td.Format=DXGI_FORMAT_R32_TYPELESS; td.BindFlags=D3D11_BIND_DEPTH_STENCIL; td.Usage=D3D11_USAGE_DEFAULT; td.CPUAccessFlags=0;
        HResult(device->CreateTexture2D(&td,nullptr,&depth),"Create private depth");
        D3D11_DEPTH_STENCIL_VIEW_DESC dd{}; dd.Format=DXGI_FORMAT_D32_FLOAT; dd.ViewDimension=D3D11_DSV_DIMENSION_TEXTURE2D;
        HResult(device->CreateDepthStencilView(depth.Get(),&dd,&depthView),"Create writable DSV"); dd.Flags=D3D11_DSV_READ_ONLY_DEPTH;
        HResult(device->CreateDepthStencilView(depth.Get(),&dd,&readOnlyDepthView),"Create readonly DSV");
        td.BindFlags=0; td.Usage=D3D11_USAGE_STAGING; td.CPUAccessFlags=D3D11_CPU_ACCESS_READ; HResult(device->CreateTexture2D(&td,nullptr,&depthReadback),"Create depth readback");
        sceneDepth=Texture({.75f,0,0,0},false); PixelResource(17,sceneDepth.Get());
        D3D11_DEPTH_STENCIL_DESC ds{}; ds.DepthEnable=TRUE; ds.DepthFunc=D3D11_COMPARISON_LESS_EQUAL;
        ds.DepthWriteMask=zeroWrites?D3D11_DEPTH_WRITE_MASK_ZERO:D3D11_DEPTH_WRITE_MASK_ALL;
        HResult(device->CreateDepthStencilState(&ds,&depthWrite),"Create fixture single-pass opaque depth-write state");
        ds.DepthWriteMask=D3D11_DEPTH_WRITE_MASK_ZERO; HResult(device->CreateDepthStencilState(&ds,&depthRead),"Create fixture legacy published-depth ZERO state");
        ds.DepthEnable=FALSE; HResult(device->CreateDepthStencilState(&ds,&depthOff),"Create fixture legacy depth-off ZERO state");
        D3D11_BLEND_DESC bd{};
        for (unsigned mode=0;mode<3;++mode) {
            auto& b=bd.RenderTarget[0]; b.BlendEnable=TRUE; b.RenderTargetWriteMask=D3D11_COLOR_WRITE_ENABLE_ALL;
            b.SrcBlend=D3D11_BLEND_ONE; b.DestBlend=mode==0?D3D11_BLEND_ONE:D3D11_BLEND_INV_SRC_ALPHA; b.BlendOp=D3D11_BLEND_OP_ADD;
            b.SrcBlendAlpha=D3D11_BLEND_ZERO; b.DestBlendAlpha=D3D11_BLEND_ONE; b.BlendOpAlpha=D3D11_BLEND_OP_ADD;
            HResult(device->CreateBlendState(&bd,&blends[mode]),"Create production-equivalent legacy blend fixture");
        }
        D3D11_RASTERIZER_DESC rd{}; rd.FillMode=D3D11_FILL_SOLID; rd.CullMode=D3D11_CULL_NONE; rd.FrontCounterClockwise=TRUE; rd.DepthClipEnable=TRUE;
        ComPtr<ID3D11RasterizerState> raster; HResult(device->CreateRasterizerState(&rd,&raster),"Create frozen facing raster fixture"); context->RSSetState(raster.Get());
        const D3D11_VIEWPORT viewport{0,0,float(Width),float(Height),0,1}; context->RSSetViewports(1,&viewport);
        context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST); context->IASetInputLayout(nullptr);
        D3D11_SAMPLER_DESC samplerDesc{}; samplerDesc.Filter=D3D11_FILTER_MIN_MAG_MIP_LINEAR; samplerDesc.AddressU=samplerDesc.AddressV=samplerDesc.AddressW=D3D11_TEXTURE_ADDRESS_CLAMP; samplerDesc.MaxLOD=D3D11_FLOAT32_MAX;
        ComPtr<ID3D11SamplerState> sampler; HResult(device->CreateSamplerState(&samplerDesc,&sampler),"Create clamp sampler"); auto* sam=sampler.Get();
        for (unsigned slot=0;slot<5;++slot) context->PSSetSamplers(slot,1,&sam);
        for (unsigned slot=0;slot<14;++slot) { constantData[slot].resize(16384); Flush(slot); }
        auto material=Texture({1,1,1,.37f},true); for (unsigned slot=40;slot<=46;++slot) PixelResource(slot,material.Get());
        auto sh=Texture({0,0,0,0},false); PixelResource(76,sh.Get()); PixelResource(77,sh.Get());
        pixels.open(output+"/pixels.csv"); pixels << std::setprecision(10) << "image,label,pixel,r,g,b,a\n";
        pixelBinary.open(output+"/images.rgba32f",std::ios::binary);
        if (!pixels || !pixelBinary) throw std::runtime_error("Cannot open pixel evidence");
    }
    ComPtr<ID3D11Buffer> Buffer(const void* data,unsigned bytes,unsigned bind,unsigned stride=0)
    {
        D3D11_BUFFER_DESC d{}; d.ByteWidth=bytes; d.BindFlags=bind; d.Usage=D3D11_USAGE_DEFAULT;
        if (stride) { d.StructureByteStride=stride; d.MiscFlags=D3D11_RESOURCE_MISC_BUFFER_STRUCTURED; }
        const D3D11_SUBRESOURCE_DATA initial{data,0,0}; ComPtr<ID3D11Buffer> b;
        HResult(device->CreateBuffer(&d,data?&initial:nullptr,&b),"Create buffer"); return b;
    }
    ComPtr<ID3D11ShaderResourceView> Structured(const void* data,unsigned count,unsigned stride)
    {
        auto b=Buffer(data,count*stride,D3D11_BIND_SHADER_RESOURCE,stride); ComPtr<ID3D11ShaderResourceView> s;
        HResult(device->CreateShaderResourceView(b.Get(),nullptr,&s),"Create structured view"); return s;
    }
    ComPtr<ID3D11ShaderResourceView> Texture(Float4 color,bool array)
    {
        std::vector<Float4> texels(Width*Height,color); const D3D11_SUBRESOURCE_DATA initial{texels.data(),Width*sizeof(Float4),0};
        D3D11_TEXTURE2D_DESC d{}; d.Width=Width; d.Height=Height; d.ArraySize=d.MipLevels=1; d.SampleDesc.Count=1; d.Format=DXGI_FORMAT_R32G32B32A32_FLOAT; d.Usage=D3D11_USAGE_IMMUTABLE; d.BindFlags=D3D11_BIND_SHADER_RESOURCE;
        ComPtr<ID3D11Texture2D> texture; HResult(device->CreateTexture2D(&d,&initial,&texture),"Create fixture texture");
        D3D11_SHADER_RESOURCE_VIEW_DESC s{}; s.Format=d.Format; s.ViewDimension=array?D3D11_SRV_DIMENSION_TEXTURE2DARRAY:D3D11_SRV_DIMENSION_TEXTURE2D;
        if (array) { s.Texture2DArray.MipLevels=1; s.Texture2DArray.ArraySize=1; } else s.Texture2D.MipLevels=1;
        ComPtr<ID3D11ShaderResourceView> view; HResult(device->CreateShaderResourceView(texture.Get(),&s,&view),"Create fixture texture view"); return view;
    }
    void PixelResource(unsigned slot,ID3D11ShaderResourceView* s) { context->PSSetShaderResources(slot,1,&s); }
    void VertexResource(unsigned slot,ID3D11ShaderResourceView* s) { context->VSSetShaderResources(slot,1,&s); }
    template<class T> void Set(unsigned slot,unsigned offset,const T& value)
    {
        if (slot>=14 || offset+sizeof(T)>65536) throw std::runtime_error("Invalid constant range");
        std::memcpy(reinterpret_cast<char*>(constantData[slot].data())+offset,&value,sizeof(T));
    }
    template<class T> void Set(Reflection::Field f,const T& value) { Set(f.slot,f.offset,value); }
    void Flush(unsigned slot)
    {
        if (!constantBuffers[slot]) constantBuffers[slot]=Buffer(constantData[slot].data(),65536,D3D11_BIND_CONSTANT_BUFFER);
        else context->UpdateSubresource(constantBuffers[slot].Get(),0,nullptr,constantData[slot].data(),0,0);
        auto* b=constantBuffers[slot].Get(); context->PSSetConstantBuffers(slot,1,&b); context->VSSetConstantBuffers(slot,1,&b);
    }
    void Update(ID3D11ShaderResourceView* view,const void* data)
    {
        ComPtr<ID3D11Resource> resource; view->GetResource(&resource); context->UpdateSubresource(resource.Get(),0,nullptr,data,0,0);
    }
    void BeginColor(Float4 background,ID3D11PixelShader* ps,bool opaque,int blend=-1)
    {
        auto* targetPointer=targetView.Get(); context->OMSetRenderTargets(1,&targetPointer,opaque?depthView.Get():nullptr);
        context->ClearRenderTargetView(targetView.Get(),&background.x);
        if (opaque) context->ClearDepthStencilView(depthView.Get(),D3D11_CLEAR_DEPTH,1,0);
        context->OMSetDepthStencilState(opaque?depthWrite.Get():depthOff.Get(),0);
        context->OMSetBlendState(blend<0?nullptr:blends[static_cast<unsigned>(blend)].Get(),nullptr,~0u);
        context->PSSetShader(ps,nullptr,0);
    }
    void BindPublishedTransparent(ID3D11PixelShader* ps,unsigned blend)
    {
        // Fixture for the completed private depth's legacy consumer. No color/depth clear.
        auto* targetPointer=targetView.Get(); context->OMSetRenderTargets(1,&targetPointer,readOnlyDepthView.Get());
        context->OMSetDepthStencilState(depthRead.Get(),0); context->OMSetBlendState(blends[blend].Get(),nullptr,~0u);
        context->PSSetShader(ps,nullptr,0);
    }
    void Draw(unsigned count=1) { context->DrawInstanced(3,count,0,0); ++draws; }
    Image Read(const std::string& label)
    {
        context->CopyResource(readback.Get(),target.Get()); D3D11_MAPPED_SUBRESOURCE mapped{};
        HResult(context->Map(readback.Get(),0,D3D11_MAP_READ,0,&mapped),"Read color"); Image result(Width*Height);
        for (unsigned y=0;y<Height;++y) std::memcpy(result.data()+y*Width,static_cast<const char*>(mapped.pData)+y*mapped.RowPitch,Width*sizeof(Float4));
        context->Unmap(readback.Get(),0);
        pixelBinary.write(reinterpret_cast<const char*>(result.data()),static_cast<std::streamsize>(result.size()*sizeof(Float4)));
        for (unsigned p:{0u,Width*Height/2,Width*Height-1}) { const auto v=result[p]; pixels << images << ',' << label << ',' << p << ',' << v.x << ',' << v.y << ',' << v.z << ',' << v.w << '\n'; }
        ++images; return result;
    }
    std::vector<float> ReadDepth()
    {
        context->OMSetRenderTargets(0,nullptr,nullptr); context->CopyResource(depthReadback.Get(),depth.Get()); D3D11_MAPPED_SUBRESOURCE mapped{};
        HResult(context->Map(depthReadback.Get(),0,D3D11_MAP_READ,0,&mapped),"Read private depth"); std::vector<float> result(Width*Height);
        for (unsigned y=0;y<Height;++y) std::memcpy(result.data()+y*Width,static_cast<const char*>(mapped.pData)+y*mapped.RowPitch,Width*sizeof(float));
        context->Unmap(depthReadback.Get(),0); return result;
    }
    unsigned Diagnostics()
    {
        context->ClearState(); context->Flush(); std::ofstream log(directory+"/d3d-debug.txt");
        unsigned errors=0,warnings=0; const auto count=queue->GetNumStoredMessagesAllowedByRetrievalFilter();
        log << "WARP debug required=1; stored=" << count << "; discarded=" << queue->GetNumMessagesDiscardedByMessageCountLimit() << '\n';
        for (UINT64 i=0;i<count;++i) {
            SIZE_T size=0; HResult(queue->GetMessage(i,nullptr,&size),"Get debug message size"); std::vector<char> storage(size); auto* m=reinterpret_cast<D3D11_MESSAGE*>(storage.data()); HResult(queue->GetMessage(i,m,&size),"Get debug message");
            log << "severity=" << m->Severity << " id=" << m->ID << ' ' << m->pDescription << '\n';
            if (m->Severity<=D3D11_MESSAGE_SEVERITY_ERROR) ++errors;
            if (m->Severity==D3D11_MESSAGE_SEVERITY_WARNING) ++warnings;
        }
        Check(queue->GetNumMessagesDiscardedByMessageCountLimit()==0,"D3D diagnostics must not be truncated");
        Check(errors==0,"D3D error/corruption count="+std::to_string(errors));
        Check(warnings==0,"D3D warning count="+std::to_string(warnings));
        std::cout << "D3D_ERRORS=" << errors << " D3D_WARNINGS=" << warnings << '\n'; return errors+warnings;
    }
};
void Equal(const Image& a,const Image& b,const std::string& label,const char* category="general",bool bitwise=false)
{
    bool equal=a.size()==b.size();
    if (equal && bitwise) equal=std::memcmp(a.data(),b.data(),a.size()*sizeof(Float4))==0;
    else if (equal) for (unsigned p=0;p<a.size();++p) for (unsigned c=0;c<4;++c) equal=equal && Near((&a[p].x)[c],(&b[p].x)[c]);
    Check(equal,label,category);
}
void AlphaOne(const Image& image,const std::string& label)
{
    bool valid=true; for (const auto p:image) valid=valid && p.w==1 && std::isfinite(p.x) && std::isfinite(p.y) && std::isfinite(p.z);
    Check(valid,label+" OPAQUE_ALPHA finite RGB and alpha exactly 1","alpha");
}

struct Scene
{
    Device& gpu; Reflection reflection;
    Fixture fixture{{0,0,0,0},{0,0,10,0},{0,0,10,.5f},{.9f,.8f,.7f,1},{.7f,.6f,.5f,1},{1,0,0,0}};
    Fog fog{{.1f,.06f,1.3f,.8f},{.16f,.32f,.55f,0},{.65f,.42f,.21f,0},{RenderFrame,1,0,0}};
    Surface surface{{.2f,.4f,.6f,1},{0,0,0,0},{0,.65f,1,.04f},{1,0,1,1},{~0u,~0u,~0u,~0u},{~0u,~0u,~0u,~0u},{0,0,0,4}};
    Render render{}; UInt4 lighting{1,RenderFrame,0,0};
    ComPtr<ID3D11ShaderResourceView> surfaces,renders;
    unsigned ll=0,ehf=0,disableVanilla=0,ibl=0; float density=80,original=.7f;
    Float4 frameFlags{1,1,1,0};
    Reflection::Field linearLighting,enabled,fogDensity,disable,originalAmount;
    Scene(Device& g,const std::string& bytes):gpu(g),reflection(Load(bytes))
    {
        reflection.Dump(g.directory+"/opaque-bindings.csv");
        linearLighting=reflection.Find("linearLightingSettings","enableLinearLighting"); enabled=reflection.Find("exponentialHeightFogSettings","enabled");
        fogDensity=reflection.Find("exponentialHeightFogSettings","fogDensity"); disable=reflection.Find("exponentialHeightFogSettings","disableVanillaFog"); originalAmount=reflection.Find("exponentialHeightFogSettings","originalFogColorAmount");
        gpu.Set(reflection.Find("FrameCountAlwaysActive"),RenderFrame); gpu.Set(reflection.Find("FrameCount"),0u);
        gpu.Set(reflection.Find("CameraData"),Float4{100,.1f,99.9f,10}); gpu.Set(reflection.Find("BufferDim"),Float4{float(Width),float(Height),1.f/Width,1.f/Height});
        constexpr float a0=.28209479177387814347f;
        gpu.Set(reflection.Find("AmbientSHR"),Float4{.8f/a0,0,0,0}); gpu.Set(reflection.Find("AmbientSHG"),Float4{.6f/a0,0,0,0}); gpu.Set(reflection.Find("AmbientSHB"),Float4{.4f/a0,0,0,0});
        gpu.Set(reflection.Find("DirLightColor"),Float4{}); gpu.Set(reflection.Find("DirLightDirection"),Float4{0,0,1,0}); gpu.Set(reflection.Find("InInterior"),1u);
        for (const auto* field:{"ambientGamma","ambientMult","lightGamma","directionalLightMult","pointLightMult","dirLightMult"}) gpu.Set(reflection.Find("linearLightingSettings",field),1.f);
        gpu.Set(reflection.Find("linearLightingSettings","fogGamma"),1.25f); gpu.Set(reflection.Find("linearLightingSettings","fogAlphaGamma"),1.4f);
        gpu.Set(reflection.Find("iblSettings","DALCMode"),2u); gpu.Set(reflection.Find("iblSettings","DALCAmount"),.7f);
        gpu.Set(reflection.Find("iblSettings","FogAmount"),.35f); gpu.Set(reflection.Find("iblSettings","PreserveFogLuminance"),0u);
        gpu.Set(reflection.Find("exponentialHeightFogSettings","fogHeightFalloff"),0.f); gpu.Set(reflection.Find("exponentialHeightFogSettings","startDistance"),0.f);
        gpu.Set(reflection.Find("exponentialHeightFogSettings","fogInscatteringColor"),Float4{.15f,.25f,.4f,.6f});
        // Actual EHF clip.w is positive for camera-relative -Z. No alternative projection API.
        const std::array<float,16> viewProjection{1,0,0,0,0,1,0,0,0,0,-100.f/99.9f,-10.f/99.9f,0,0,-1,0};
        gpu.Set(reflection.Find("CameraViewProj"),viewProjection);
        gpu.Set(reflection.Find("DynamicResolutionParams1"),Float4{1,1,1,1}); gpu.Set(reflection.Find("DynamicResolutionParams2"),Float4{1,1,1,1});
        render.slots={~0u,0,0,0}; render.uv={1,1,0,0}; render.light={1,0,0,0}; render.textures={~0u,~0u,~0u,~0u};
        for (auto& size:render.sizes) size={1,0,0,0}; for (auto& color:render.colors) color={1,1,1,1};
        surfaces=gpu.Structured(&surface,1,sizeof(Surface)); renders=gpu.Structured(&render,1,sizeof(Render));
        gpu.PixelResource(39,surfaces.Get()); gpu.PixelResource(1,renders.Get());
        const std::array<UInt4,4> publication{{{11,22,SimulationFrame,41},{33,44,SimulationFrame,1},{11,22,33,44},{SimulationFrame,41,2,0}}};
        gpu.Set(4,0,publication); Frame frame{}; frame.index=SimulationFrame; gpu.Set(1,0,frame); gpu.Flush(1); gpu.Flush(4); Sync();
        unsigned slot=0; Check(reflection.Binding("MeshOpaqueFogCB",&slot) && slot==9,"Opaque-only fog b9 slot");
        for (const auto& item:std::array<std::pair<const char*,unsigned>,4>{{{"MeshOpaqueFogParameters",0},{"MeshOpaqueFogNearColor",16},{"MeshOpaqueFogFarColor",32},{"MeshOpaqueFogPublication",48}}}) {
            const auto field=reflection.Find(item.first); Check(field.slot==9 && field.offset==item.second && field.size==16,"Fog field layout "+std::string(item.first));
        }
        auto* cb=reflection.shader->GetConstantBufferByName("MeshOpaqueFogCB"); D3D11_SHADER_BUFFER_DESC desc{}; HResult(cb->GetDesc(&desc),"Get FogCB layout"); Check(desc.Size==64,"FogCB is exactly 64 bytes");
        Check(!reflection.Binding("MeshOpacityTextures"),"Opaque must not reflect opacity coverage sampler");
        Check(!reflection.Binding("ExponentialHeightFogIntegratedLightScattering"),"Opaque never consumes unauthorized t19 volumetric fog");
        D3D11_SHADER_DESC shaderDescription{}; HResult(reflection.shader->GetDesc(&shaderDescription),"Get opaque resource set");
        bool sceneDepthUnused=true;
        for (unsigned i=0;i<shaderDescription.BoundResources;++i) {
            D3D11_SHADER_INPUT_BIND_DESC binding{}; HResult(reflection.shader->GetResourceBindingDesc(i,&binding),"Get opaque binding");
            sceneDepthUnused=sceneDepthUnused && !(binding.Type==D3D_SIT_TEXTURE && binding.BindPoint==17);
        }
        Check(sceneDepthUnused,"Current opaque EHF/color does not reflect or consume t17");
    }
    void Sync()
    {
        gpu.Set(0,0,fixture); gpu.Set(8,0,lighting); gpu.Set(9,0,fog);
        gpu.Set(linearLighting,ll); gpu.Set(enabled,ehf); gpu.Set(fogDensity,density); gpu.Set(disable,disableVanilla); gpu.Set(originalAmount,original);
        gpu.Set(reflection.Find("iblSettings","EnableIBL"),ibl); gpu.Set(reflection.Find("FrameParams"),frameFlags);
        gpu.Update(surfaces.Get(),&surface); gpu.Update(renders.Get(),&render);
        for (unsigned slot:{0u,5u,6u,8u,9u,12u}) gpu.Flush(slot);
    }
    Image Pixel(const std::string& label,bool opaque,unsigned variant=0,unsigned path=1,int blend=-1,Float4 background={.13f,.17f,.23f,.19f})
    {
        Sync(); gpu.context->VSSetShader(gpu.fixtureVertex[(variant&2)?1:0].Get(),nullptr,0);
        gpu.BeginColor(background,opaque?gpu.opaquePixel.Get():gpu.transparentPixel[variant][path].Get(),opaque,blend); gpu.Draw(); return gpu.Read(label);
    }
};
// Independent CPU numeric oracle restricted to the CS analytical horizontal-
// density fixture (height falloff/start/directional scattering are exactly zero).
// Production never uses this formula; production calls the existing NoVolumetric API.
Float4 FogReference(Float4 linear,const Scene& s)
{
    if (s.fog.publication.y!=1 || s.fog.publication.x!=RenderFrame || !s.frameFlags.y || !s.frameFlags.z) { linear.w=1; return linear; }
    const double length=std::sqrt(double(s.fixture.view.x)*s.fixture.view.x+double(s.fixture.view.y)*s.fixture.view.y+double(s.fixture.view.z)*s.fixture.view.z);
    const double parameter=std::min(double(s.fog.parameters.w),std::pow(std::clamp(length*s.fog.parameters.y-s.fog.parameters.x,0.,1.),double(s.fog.parameters.z)));
    Float4 native=Lerp(s.fog.nearColor,s.fog.farColor,float(parameter));
    const double factor=s.ll?std::pow(parameter,1.4):parameter;
    for (unsigned c=0;c<3;++c) { if (s.ll) (&native.x)[c]=float(std::pow(std::abs((&native.x)[c]),1.25)); if (s.ibl && (s.lighting.x&2) && s.lighting.y==RenderFrame) (&native.x)[c]=(&native.x)[c]*.65f+std::array<float,3>{.8f,.6f,.4f}[c]*.7f*.35f; }
    Float4 working=linear; if (!s.ll) for (unsigned c=0;c<3;++c) (&working.x)[c]=float(std::pow(std::abs((&working.x)[c]),1./1.6));
    if (s.ehf) {
        const double rayLength=std::sqrt(double(s.fixture.world.x-s.fixture.camera.x)*(s.fixture.world.x-s.fixture.camera.x)+double(s.fixture.world.y-s.fixture.camera.y)*(s.fixture.world.y-s.fixture.camera.y)+double(s.fixture.world.z-s.fixture.camera.z)*(s.fixture.world.z-s.fixture.camera.z));
        const double opacity=s.density<=0?0:1-std::exp2(-double(s.density)*.001*std::log(2.)*rayLength);
        if (!s.disableVanilla) working=Lerp(working,native,float(factor));
        Float4 scatter{}; for (unsigned c=0;c<3;++c) (&scatter.x)[c]=float(((&native.x)[c]*s.original+std::array<float,3>{.15f,.25f,.4f}[c]*.6)*opacity);
        working=Lerp(working,scatter,float(opacity));
    } else working=Lerp(working,native,float(factor));
    if (!s.ll) for (unsigned c=0;c<3;++c) (&working.x)[c]=float(std::pow(std::abs((&working.x)[c]),1.6));
    working.w=1; return working;
}
void Numeric(const Image& result,Float4 reference,const std::string& label)
{
    bool valid=true; for (const auto p:result) for (unsigned c=0;c<4;++c) valid=valid && Near((&p.x)[c],(&reference.x)[c]);
    Check(valid,label+" CS fog reference"); AlphaOne(result,label);
}

void OpaqueCases(Scene& s,unsigned& cases)
{
    const auto originalSurface=s.surface; const auto originalFog=s.fog;
    for (unsigned ll=0;ll<2;++ll) for (unsigned unlit=0;unlit<2;++unlit) {
        s.ll=ll; s.surface.channels.w=4|unlit; s.fog.publication.y=0; s.ehf=0; s.render.soft={}; s.fixture.tint.w=s.fixture.vertex.w=s.surface.base.w=1;
        const auto clear=s.Pixel("opaque-material-reference",true); AlphaOne(clear,"positive material");
        Check(clear[0].x>1e-5f && clear[0].y>1e-5f && clear[0].z>1e-5f,"Nonvacuous PBR/Unlit positive, emission zero");
        s.fog.publication.y=1;
        for (unsigned ehf=0;ehf<2;++ehf) for (unsigned ibl=0;ibl<2;++ibl) for (float density:{0.f,60.f,160.f}) for (float original:{0.f,.7f,1.2f}) for (unsigned colors=0;colors<2;++colors) for (unsigned disable=0;disable<2;++disable) {
            s.ehf=ehf; s.ibl=ibl; s.lighting.x=ibl?3u:1u; s.density=density; s.original=original; s.disableVanilla=disable;
            if (colors) { s.fog.nearColor={.55f,.14f,.27f,0}; s.fog.farColor={.21f,.72f,.36f,0}; s.fog.parameters={.05f,.075f,2,.65f}; } else s.fog=originalFog;
            // Capture a material-only reference in the SAME IBL / LL domain.
            s.fog.publication.y=0; const auto material=s.Pixel("same-domain-material",true); s.fog.publication.y=1;
            const auto result=s.Pixel("opaque-fog-matrix",true); Numeric(result,FogReference(material[0],s),"LL="+std::to_string(ll)+" EHF="+std::to_string(ehf)); ++cases;
        }
        s.ibl=0; s.lighting.x=1; s.density=80; s.original=.7f; s.disableVanilla=0; s.fog=originalFog;
        for (unsigned ehf=0;ehf<2;++ehf) {
            s.ehf=ehf; s.surface.base.w=1; s.fixture.tint.w=s.fixture.vertex.w=1; s.render.soft={};
            const auto full=s.Pixel("opaque-full-coverage",true);
            for (float alpha:{0.f,.35f,1.f}) for (unsigned soft=0;soft<2;++soft) {
                s.surface.base.w=alpha; s.fixture.tint.w=alpha; s.fixture.vertex.w=alpha; s.render.soft=soft?Float4{4,8,0,0}:Float4{};
                // Invalid opacity slice must not discard Opaque: the entire channel is ignored.
                s.surface.textures0.y=0xfffffffeu;
                const auto a=s.Pixel("opaque-alpha-soft-near-ignore-A",true,0,1,-1,{.9f,.1f,.3f,.01f});
                const auto b=s.Pixel("opaque-alpha-soft-near-ignore-B",true,0,1,-1,{.02f,.8f,.4f,.97f});
                Equal(a,full,"Opaque ignores surface/vertex/life alpha, opacity texture, soft/near","alpha",true);
                Equal(a,b,"Opaque background-independent RGB/alpha","alpha",true); AlphaOne(a,"Opaque ignore coverage"); ++cases;
            }
            s.surface.textures0.y=~0u;
        }
        s.surface.base.w=s.fixture.tint.w=s.fixture.vertex.w=1; s.render.soft={}; s.ehf=1; s.fog=originalFog;
        for (unsigned publication=0;publication<4;++publication) for (unsigned gate=0;gate<3;++gate) {
            s.fog.publication={publication==2?RenderFrame+1:RenderFrame,publication==1?0u:publication==3?2u:1u,0,0};
            s.frameFlags={1,gate==1?0.f:1.f,gate==2?0.f:1.f,0};
            const auto result=s.Pixel("opaque-fog-publication-frameparams",true); Numeric(result,FogReference(clear[0],s),"wrong/missing frame or native FrameParams gate"); ++cases;
        }
        s.frameFlags={1,1,1,0}; s.fog=originalFog;
    }
    // Existing b5 always-active frame guard is independent of b1 simulation=7.
    s.ll=1; s.ehf=0; s.fog.publication.y=0; s.surface=originalSurface; s.surface.channels.w=4; s.lighting={1,RenderFrame+1,0,0};
    const auto stale=s.Pixel("opaque-stale-lighting",true); Numeric(stale,{0,0,0,1},"stale PBR publication");
    s.surface.emission={.11f,.2f,.31f,0}; const auto emission=s.Pixel("opaque-independent-emission",true); Numeric(emission,{.11f,.2f,.31f,1},"independent emission survives stale lighting");
    s.surface=originalSurface; s.lighting={1,RenderFrame,0,0}; s.fog=originalFog;
}

void TransparentCases(Scene& s,unsigned& cases)
{
    const auto surface=s.surface; s.fixture.tint={.9f,.8f,.7f,1}; s.fixture.vertex={.7f,.6f,.5f,.4f}; s.fog.publication={RenderFrame,1,0,0}; s.frameFlags={1,1,1,0};
    s.ibl=0; s.lighting={1,RenderFrame,0,0}; s.density=80; s.original=.7f; s.disableVanilla=0;
    for (unsigned variant=0;variant<8;++variant) for (unsigned ll=0;ll<2;++ll) for (unsigned unlit=0;unlit<2;++unlit) {
        s.ll=ll; s.surface.channels.w=4|unlit; s.ehf=0; s.surface.base.w=1; s.fixture.tint.w=s.fixture.vertex.w=1; s.render.soft={};
        const auto material=s.Pixel("transparent-uncovered-material",false,variant,0);
        Check(material[0].x>1e-5f && material[0].w==1,"Transparent material positive is nonempty","legacy");
        for (float alpha:{0.f,.35f,1.f}) for (unsigned fog=0;fog<2;++fog) for (unsigned soft=0;soft<2;++soft) for (unsigned blend=0;blend<3;++blend) {
            s.surface.base.w=.65f; s.fixture.tint.w=alpha; s.fixture.vertex.w=.4f; s.ehf=fog; s.render.soft=soft?Float4{1,.5f,0,0}:Float4{};
            const auto baseline=s.Pixel("transparent-baseline-"+std::to_string(variant),false,variant,0,int(blend));
            const auto current=s.Pixel("transparent-current-"+std::to_string(variant),false,variant,1,int(blend));
            Equal(baseline,current,"Frozen old full include tree versus current transparent pixel matrix","legacy",true);
            double coverage=.65*alpha*.4;
            if (soft) { const double particleDepth=10./(100.-.5*99.9),backgroundDepth=10./(100.-.75*99.9); coverage*=std::clamp(backgroundDepth-particleDepth,0.,1.)*std::clamp(particleDepth/.5,0.,1.); }
            if (fog) coverage*=std::exp2(-.08*std::log(2.)*10.);
            bool valid=true;
            for (const auto p:current) {
                for (unsigned c=0;c<3;++c) {
                    const double background=std::array<double,3>{.13,.17,.23}[c];
                    const double expected=(&material[0].x)[c]*coverage+background*(blend==0?1.:1.-coverage);
                    valid=valid && Near((&p.x)[c],expected);
                }
                valid=valid && Near(p.w,.19);
            }
            Check(valid,"Transparent original opacity*soft*near*(1-fog.w) and ONE blend equations","legacy"); ++cases;
        }
    }
    s.surface=surface; s.fixture.tint.w=s.fixture.vertex.w=1; s.render.soft={}; s.ehf=0;
}

void DepthGuards(Scene& s,const std::string& shaderDirectory,unsigned& cases)
{
    for (unsigned variant=0;variant<8;++variant) {
        Reflection old(Load(shaderDirectory+"/current-"+std::to_string(variant & ~1u)+".bin")); Check(!old.Binding("MeshOpaqueFogCB"),"Transparent has no b9 fog resource variant="+std::to_string(variant),"legacy");
    }
    const auto fixture=s.fixture; const auto surface=s.surface; const auto lighting=s.lighting; const auto fog=s.fog;
    constexpr Float4 background{.13f,.17f,.23f,.19f};
    for (unsigned test=0;test<7;++test) {
        s.fixture=fixture; s.surface=surface; s.lighting={0,0,0,0}; s.surface.channels.w=0; s.fog.publication.y=0;
        if (test==1) s.fixture.flags.x=0;
        if (test==2) s.fixture.flags.z=99;
        if (test==3) s.fixture.flags.y=1;
        if (test==4) { s.fixture.flags.y=1; s.surface.channels.w=2; }
        s.Sync(); if (test==5) { s.gpu.Set(4,60,1u); s.gpu.Flush(4); }
        if (test==6) { s.gpu.Set(5,s.reflection.Find("FrameCountAlwaysActive").offset,999u); s.gpu.Flush(5); }
        s.gpu.context->VSSetShader(s.gpu.fixtureVertex[0].Get(),nullptr,0);
        s.gpu.BeginColor(background,s.gpu.opaquePixel.Get(),true); s.gpu.Draw();
        const auto color=s.gpu.Read("opaque-color-guard-"+std::to_string(test)); const auto depth=s.gpu.ReadDepth();
        const bool writes=test==0 || test==4 || test==6;
        bool valid=true,paired=true;
        for (unsigned p=0;p<depth.size();++p) { valid=valid && Near(depth[p],writes?.5:1.); paired=paired && color[p].w==(writes?1.f:background.w); }
        Check(valid,"OPAQUE_DEPTH_WRITE mesh/b4/material/front/double-sided guard test="+std::to_string(test),"depth");
        Check(paired,"OPAQUE_COLOR_DEPTH_PAIR same production fragment guard test="+std::to_string(test),"depth"); ++cases;
        s.gpu.Set(4,60,0u); s.gpu.Flush(4); s.gpu.Set(s.reflection.Find("FrameCountAlwaysActive"),RenderFrame); s.gpu.Flush(5);
    }
    s.fixture=fixture; s.surface=surface; s.lighting=lighting; s.fog=fog;
}

void RealVertexOverlap(Scene& s,unsigned& cases,unsigned& publicationCases)
{
    auto& g=s.gpu; s.ll=1; s.ehf=0; s.ibl=0; s.lighting={1,RenderFrame,0,0}; s.fog.publication.y=0; s.Sync();
    Frame frame{}; frame.index=SimulationFrame; frame.camera={0,0,10,0};
    frame.view[0]=frame.view[5]=1; frame.view[10]=-1; frame.view[15]=1;
    frame.projection[0]=frame.projection[5]=1; frame.projection[10]=100.f/99.9f; frame.projection[11]=-10.f/99.9f; frame.projection[14]=1;
    frame.inverseView[0]=frame.inverseView[5]=1; frame.inverseView[10]=-1; frame.inverseView[15]=1; g.Set(1,0,frame); g.Flush(1);
    Particle particle{}; particle.position={0,0,8}; particle.maxLife=1; particle.life=.25f; particle.size=1; particle.color={1,1,1};
    const auto particles=g.Structured(&particle,1,sizeof(particle)); g.VertexResource(0,particles.Get()); const unsigned list=0; const auto lists=g.Structured(&list,1,4); g.VertexResource(1,lists.Get());
    Render render=s.render; for (auto& color:render.colors) color={1,1,1,.2f}; render.soft={5,5,0,0};
    const auto renders=g.Structured(&render,1,sizeof(render)); g.VertexResource(2,renders.Get()); g.PixelResource(1,renders.Get());
    const std::array<Vertex,6> vertices{{{{-16,-16,0},{0,0,1},{0,0},{1,0,0,1},{1,1,1,.3f}},{{48,-16,0},{0,0,1},{1,0},{1,0,0,1},{1,1,1,.3f}},{{-16,48,0},{0,0,1},{0,1},{1,0,0,1},{1,1,1,.3f}},{{-16,-16,-3},{0,0,1},{0,0},{1,0,0,1},{1,1,1,.4f}},{{48,-16,-3},{0,0,1},{1,0},{1,0,0,1},{1,1,1,.4f}},{{-16,48,-3},{0,0,1},{0,1},{1,0,0,1},{1,1,1,.4f}}}};
    const std::array<UInt4,2> triangles{{{0,1,2,0},{3,4,5,1}}}; auto vertexView=g.Structured(vertices.data(),6,sizeof(Vertex)); auto triangleView=g.Structured(triangles.data(),2,16);
    g.VertexResource(11,vertexView.Get()); g.VertexResource(12,triangleView.Get());
    MeshEmitter emitter{}; emitter.mode={0,0,0,1}; emitter.states={0,1,0,0}; emitter.scale={1,1,1,0}; emitter.offset=emitter.orientation={0,0,0,1}; emitter.publication={11,22,SimulationFrame,41};
    auto emitters=g.Structured(&emitter,1,sizeof(emitter)); g.VertexResource(13,emitters.Get()); const MeshState state{{0,0,0,1},{0,0,0,1},{0,0,0},1}; auto states=g.Structured(&state,1,sizeof(state)); g.VertexResource(14,states.Get());
    const UInt4 draw{0,2,0,1}; auto drawsView=g.Structured(&draw,1,16); g.VertexResource(15,drawsView.Get());
    std::array<Surface,2> surfaces{s.surface,s.surface}; surfaces[0].base={.2f,.4f,.6f,.2f}; surfaces[1].base={.8f,.15f,.3f,.4f}; surfaces[0].channels.w=surfaces[1].channels.w=4;
    auto materials=g.Structured(surfaces.data(),2,sizeof(Surface)); g.PixelResource(39,materials.Get());
    std::array<std::array<unsigned,2>,2> references{{{0,0},{0,1}}}; auto refs=g.Structured(references.data(),2,8); g.VertexResource(10,refs.Get());
    std::array<ComPtr<ID3D11ShaderResourceView>,2> singleReferences;
    ComPtr<ID3D11Resource> referenceBuffer; refs->GetResource(&referenceBuffer);
    for (unsigned i=0;i<2;++i) {
        D3D11_SHADER_RESOURCE_VIEW_DESC description{}; description.Format=DXGI_FORMAT_UNKNOWN; description.ViewDimension=D3D11_SRV_DIMENSION_BUFFER;
        description.Buffer.FirstElement=i; description.Buffer.NumElements=1;
        HResult(g.device->CreateShaderResourceView(referenceBuffer.Get(),&description,&singleReferences[i]),"Create one-reference draw fixture view");
    }
    auto drawReferences=[&](unsigned separate) {
        if (!separate) { g.VertexResource(10,refs.Get()); g.Draw(2); }
        else for (const auto& reference:singleReferences) {
            // SV_InstanceID resets to zero for each draw. StartInstanceLocation
            // offsets an IA instance stream, NOT this production SRV lookup.
            g.VertexResource(10,reference.Get()); g.Draw(1);
        }
    };
    g.context->VSSetShader(g.realVertex.Get(),nullptr,0);
    for (unsigned ll=0;ll<2;++ll) for (unsigned ehf=0;ehf<2;++ehf) {
        s.ll=ll; s.ehf=ehf; s.fog.publication={RenderFrame,1,0,0}; s.Sync();
        references={{{0,0},{0,1}}}; g.Update(refs.Get(),references.data());
        // Reference is the SAME production geometry/material with only its nearest face.
        g.VertexResource(10,singleReferences[0].Get()); g.BeginColor({.13f,.17f,.23f,.19f},g.opaquePixel.Get(),true); g.Draw(1);
        const auto nearest=g.Read("real-vs-single-pass-nearest-reference"); AlphaOne(nearest,"real Mesh VS+PS positive");
        Check(nearest[0].x>1e-5f,"Real Mesh VS PBR nearest reference is nonvacuous","nearest");
        g.VertexResource(10,singleReferences[1].Get()); g.BeginColor({.13f,.17f,.23f,.19f},g.opaquePixel.Get(),true); g.Draw(1);
        const auto farther=g.Read("real-vs-single-pass-far-positive"); AlphaOne(farther,"real Mesh VS far positive");
        Check(farther[0].x>1e-5f && !Near(farther[0].x,nearest[0].x),"Real Mesh VS far reference is visible and distinguishable","nearest");
        for (unsigned reverse=0;reverse<2;++reverse) for (unsigned separate=0;separate<2;++separate) for (unsigned background=0;background<2;++background) {
            references={{{0,reverse?1u:0u},{0,reverse?0u:1u}}}; g.Update(refs.Get(),references.data());
            g.BeginColor(background?Float4{.9f,.1f,.2f,.8f}:Float4{.02f,.8f,.4f,.1f},g.opaquePixel.Get(),true);
            drawReferences(separate); // Each fragment writes color AND depth; no prepass.
            const auto label="real-vs-single-pass-LL="+std::to_string(ll)+"-EHF="+std::to_string(ehf)+"-references="+std::to_string(reverse)+"-separate="+std::to_string(separate)+"-background="+std::to_string(background);
            const auto actual=g.Read(label); Equal(actual,nearest,"NEAREST_ONLY "+label,"nearest",true); AlphaOne(actual,label); ++cases;
        }
    }
    // P2 pixel fixture: the farther batch completed; the later near batch is
    // deliberately NOT submitted. This is not an engine Prepare failure injection.
    s.ll=1; s.ehf=0; s.fog.publication.y=0; s.Sync();
    references={{{0,0},{0,1}}}; g.Update(refs.Get(),references.data());
    g.VertexResource(10,singleReferences[1].Get()); g.BeginColor({.13f,.17f,.23f,.19f},g.opaquePixel.Get(),true); g.Draw(1);
    const auto completed=g.Read("completed-far-batch-skipped-near-batch"); AlphaOne(completed,"completed partial color");
    const auto published=g.ReadDepth();
    bool completedDepth=true; for (const float value:published) completedDepth=completedDepth && Near(value,100./99.9-10./99.9/5.);
    Check(completedDepth,"COMPLETED_COLOR_DEPTH only actual far fragments publish depth","depth"); ++publicationCases;
    const auto savedFixture=s.fixture; const auto savedSurface=s.surface; const auto savedRender=s.render;
    s.surface.base={.8f,.2f,.6f,.5f}; s.surface.emission={}; s.surface.channels.w=5;
    s.fixture.flags={1,0,0,0}; s.fixture.tint=s.fixture.vertex={1,1,1,1}; s.fixture.view.w=.995f; s.render.soft={}; s.Sync();
    g.PixelResource(1,s.renders.Get()); g.PixelResource(39,s.surfaces.Get()); g.context->VSSetShader(g.fixtureVertex[0].Get(),nullptr,0);
    g.BindPublishedTransparent(g.transparentPixel[0][1].Get(),1); g.Draw(1);
    Equal(g.Read("legacy-alpha-behind-completed-batch"),completed,"PUBLISHED_DEPTH preserves completed Opaque against later Alpha","depth",true); ++publicationCases;
    // The unsubmitted nearer batch owns NO depth: Alpha between it and the far
    // completed batch must remain visible, not blocked by invisible prepass data.
    s.fixture.view.w=.97f; s.Sync(); g.Draw(1);
    auto expected=completed;
    for (auto& pixel:expected) { pixel.x=.4f+pixel.x*.5f; pixel.y=.1f+pixel.y*.5f; pixel.z=.3f+pixel.z*.5f; }
    Equal(g.Read("legacy-alpha-between-skipped-and-completed"),expected,"NO_INVISIBLE_DEPTH from skipped near batch","depth");
    const auto afterAlpha=g.ReadDepth();
    Check(published.size()==afterAlpha.size() && std::memcmp(published.data(),afterAlpha.data(),published.size()*sizeof(float))==0,"Legacy Alpha keeps DepthWrite ZERO","depth"); ++publicationCases;
    s.fixture=savedFixture; s.surface=savedSurface; s.render=savedRender;
    g.VertexResource(1,nullptr); g.PixelResource(1,s.renders.Get()); g.PixelResource(39,s.surfaces.Get());
}
} // namespace

int main(int argc,char** argv) try
{
    if (argc!=4) throw std::runtime_error("usage: mesh_opaque_pixel_probe shader-directory result-directory production|depth-zero");
    const std::string source=argv[1],output=argv[2],mode=argv[3]; if (mode!="production" && mode!="depth-zero") throw std::runtime_error("Invalid mode");
    Device gpu(source,output,mode=="depth-zero"); Scene scene(gpu,source+"/opaque-ps.bin");
    unsigned opaqueCases=0,transparentCases=0,depthCases=0,nearestCases=0,publicationCases=0;
    OpaqueCases(scene,opaqueCases); TransparentCases(scene,transparentCases); DepthGuards(scene,source,depthCases); RealVertexOverlap(scene,nearestCases,publicationCases);
    const auto diagnostics=gpu.Diagnostics();
    std::ofstream summary(output+"/summary.json"); summary << "{\"pass\":" << (failures?"false":"true") << ",\"assertions\":" << assertions << ",\"failures\":" << failures << ",\"alphaFailures\":" << alphaFailures << ",\"nearestFailures\":" << nearestFailures << ",\"depthFailures\":" << depthFailures << ",\"legacyFailures\":" << legacyFailures << ",\"opaqueCases\":" << opaqueCases << ",\"transparentCases\":" << transparentCases << ",\"depthCases\":" << depthCases << ",\"nearestCases\":" << nearestCases << ",\"publicationCases\":" << publicationCases << ",\"draws\":" << draws << ",\"images\":" << images << ",\"diagnostics\":" << diagnostics << "}\n";
    std::cout << "MESH_OPAQUE_PIXEL=" << (failures?"FAIL":"PASS") << " assertions=" << assertions << " failures=" << failures << " opaque=" << opaqueCases << " transparent=" << transparentCases << " depth=" << depthCases << " nearest=" << nearestCases << " publication=" << publicationCases << " draws=" << draws << '\n';
    return failures?2:0;
} catch (const std::exception& error) { std::cerr << "MESH_OPAQUE_PIXEL=ERROR " << error.what() << '\n'; return 3; }
