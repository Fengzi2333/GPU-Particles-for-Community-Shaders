#define NOMINMAX
#include <d3d11.h>
#include <wrl/client.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>
#include "production_mesh_rasterizer.h"

using Microsoft::WRL::ComPtr;
namespace
{
constexpr unsigned Width = 192, Height = 192, FrameIndex = 7;
struct Float4 { float x, y, z, w; };
struct UInt4 { unsigned x, y, z, w; };
struct Vector { float x, y, z; };
struct Particle {
    Vector position; float life;
    Vector velocity; float maxLife;
    float size; Vector color;
    unsigned emitter; float padding[3];
};
struct Vertex { Vector position, normal; float uv[2]; Float4 tangent, color; };
struct Frame {
    float deltaTime, time; unsigned index, flags;
    Float4 camera, debug;
    float view[16], projection[16], viewProjection[16], inverseView[16];
};
struct Render {
    Float4 sizes[4], colors[4], position, soft;
    UInt4 slots;
    Float4 uv, light, base, emission, parameters;
    UInt4 textures;
};
struct MeshEmitter {
    UInt4 mode, states;
    Float4 scale, offset, orientation, initial, randomMin, randomMax, angularMin, angularMax, velocity;
    UInt4 publication, instanceIdentity;
};
struct MeshState { Float4 base, rotation; Vector angular; unsigned valid; };
struct Surface {
    Float4 base, emission, parameters, normal;
    UInt4 textures0, textures1, channels;
};
struct Reference { unsigned entry, triangle; };
struct StreamVertex { float clip[4]; Vector normal; unsigned flags[2]; };
static_assert(sizeof(Particle) == 64 && sizeof(Vertex) == 64 && sizeof(Frame) == 304);
static_assert(sizeof(Render) == 272 && sizeof(MeshEmitter) == 208 && sizeof(MeshState) == 48);
static_assert(sizeof(Surface) == 112 && sizeof(StreamVertex) == 36);
static_assert(offsetof(Frame, view) == 48 && offsetof(MeshEmitter, publication) == 176);
static_assert(offsetof(Render, base) == 208 && offsetof(Surface, channels) == 96);

unsigned assertions = 0, failures = 0, coverageFailures = 0, draws = 0;
void Check(bool value, const std::string& name, bool coverage = false)
{
    ++assertions;
    if (value) return;
    ++failures;
    if (coverage) ++coverageFailures;
    std::cerr << "FAIL " << name << '\n';
}
void HResult(HRESULT value, const char* operation)
{
    if (FAILED(value)) throw std::runtime_error(std::string(operation) + " HRESULT=" + std::to_string(static_cast<unsigned>(value)));
}
Vector operator+(Vector a, Vector b) { return {a.x+b.x,a.y+b.y,a.z+b.z}; }
Vector operator-(Vector a, Vector b) { return {a.x-b.x,a.y-b.y,a.z-b.z}; }
Vector operator*(Vector a, float b) { return {a.x*b,a.y*b,a.z*b}; }
float Dot(Vector a, Vector b) { return a.x*b.x+a.y*b.y+a.z*b.z; }
Vector Cross(Vector a, Vector b) { return {a.y*b.z-a.z*b.y,a.z*b.x-a.x*b.z,a.x*b.y-a.y*b.x}; }
Vector Unit(Vector a) { const float length = std::sqrt(Dot(a,a)); if (!(length > 0)) throw std::runtime_error("Zero vector"); return a*(1/length); }
Vector Scale(Vector a, Vector b) { return {a.x*b.x,a.y*b.y,a.z*b.z}; }
Vector Divide(Vector a, Vector b) { return {a.x/b.x,a.y/b.y,a.z/b.z}; }
float Determinant(const float* m) { return Dot({m[0],m[1],m[2]},Cross({m[4],m[5],m[6]},{m[8],m[9],m[10]})); }
std::vector<char> Load(const std::string& path)
{
    std::ifstream file(path,std::ios::binary);
    std::vector<char> result((std::istreambuf_iterator<char>(file)),{});
    if (result.empty()) throw std::runtime_error("Missing shader: " + path);
    return result;
}

struct Device
{
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    ComPtr<ID3D11Texture2D> target, staging;
    ComPtr<ID3D11RenderTargetView> targetView;
    ComPtr<ID3D11VertexShader> vertex;
    ComPtr<ID3D11PixelShader> pixel;
    ComPtr<ID3D11GeometryShader> streamShader;
    ComPtr<ID3D11RasterizerState> rasterizer;
    D3D_FEATURE_LEVEL level{};
    Device(const std::string& directory, bool oldRaster)
    {
        const D3D_FEATURE_LEVEL requested[]{D3D_FEATURE_LEVEL_11_0};
        HResult(D3D11CreateDevice(nullptr,D3D_DRIVER_TYPE_WARP,nullptr,0,requested,1,D3D11_SDK_VERSION,&device,&level,&context),"Create WARP");
        const auto vs=Load(directory+"/mesh-vs.bin"), ps=Load(directory+"/mesh-ps.bin");
        HResult(device->CreateVertexShader(vs.data(),vs.size(),nullptr,&vertex),"Create production VS");
        HResult(device->CreatePixelShader(ps.data(),ps.size(),nullptr,&pixel),"Create production PS");
        const D3D11_SO_DECLARATION_ENTRY declarations[]{
            {0,"SV_POSITION",0,0,4,0},{0,"TEXCOORD",9,0,3,0},{0,"TEXCOORD",13,0,2,0}};
        const unsigned stride=sizeof(StreamVertex);
        HResult(device->CreateGeometryShaderWithStreamOutput(vs.data(),vs.size(),declarations,3,&stride,1,D3D11_SO_NO_RASTERIZED_STREAM,nullptr,&streamShader),"Create production VS stream observer");
        // The generated function contains the exact current production descriptor statements.
        auto descriptor=ProductionMeshRasterizerDesc();
        if (oldRaster) descriptor.FrontCounterClockwise=FALSE; // Only mutation in the historical negative control.
        HResult(device->CreateRasterizerState(&descriptor,&rasterizer),"Create extracted rasterizer");
        context->RSSetState(rasterizer.Get());
        Check(descriptor.CullMode==D3D11_CULL_NONE,"Production CullNone retained");
        Check(descriptor.DepthClipEnable==TRUE,"Production depth clip retained");
        std::cout << "DEVICE=WARP feature_level=" << static_cast<unsigned>(level)
                  << " front_counter_clockwise=" << descriptor.FrontCounterClockwise
                  << " integration_sha256=" << ProductionMeshIntegrationSHA256 << '\n';
        D3D11_TEXTURE2D_DESC description{};
        description.Width=Width; description.Height=Height; description.MipLevels=description.ArraySize=1;
        description.Format=DXGI_FORMAT_R32G32B32A32_FLOAT; description.SampleDesc.Count=1;
        description.BindFlags=D3D11_BIND_RENDER_TARGET;
        HResult(device->CreateTexture2D(&description,nullptr,&target),"Create target");
        HResult(device->CreateRenderTargetView(target.Get(),nullptr,&targetView),"Create RTV");
        description.BindFlags=0; description.Usage=D3D11_USAGE_STAGING; description.CPUAccessFlags=D3D11_CPU_ACCESS_READ;
        HResult(device->CreateTexture2D(&description,nullptr,&staging),"Create staging target");
        auto* view=targetView.Get(); context->OMSetRenderTargets(1,&view,nullptr);
        const D3D11_VIEWPORT viewport{0,0,float(Width),float(Height),0,1}; context->RSSetViewports(1,&viewport);
        D3D11_DEPTH_STENCIL_DESC depth{}; depth.DepthEnable=FALSE;
        ComPtr<ID3D11DepthStencilState> depthState; HResult(device->CreateDepthStencilState(&depth,&depthState),"Create no-depth state");
        context->OMSetDepthStencilState(depthState.Get(),0);
        // No blend and no depth rejection: only the real PS's authoredFront discard owns coverage.
        context->OMSetBlendState(nullptr,nullptr,0xffffffffu);
        context->IASetInputLayout(nullptr); context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        context->VSSetShader(vertex.Get(),nullptr,0); context->PSSetShader(pixel.Get(),nullptr,0);
    }
    ComPtr<ID3D11Buffer> Buffer(const void* data,unsigned bytes,unsigned bind,unsigned stride=0)
    {
        D3D11_BUFFER_DESC descriptor{};
        descriptor.ByteWidth=bytes; descriptor.BindFlags=bind; descriptor.Usage=D3D11_USAGE_DEFAULT;
        if (stride) { descriptor.StructureByteStride=stride; descriptor.MiscFlags=D3D11_RESOURCE_MISC_BUFFER_STRUCTURED; }
        const D3D11_SUBRESOURCE_DATA initial{data,0,0};
        ComPtr<ID3D11Buffer> result;
        HResult(device->CreateBuffer(&descriptor,data?&initial:nullptr,&result),"Create buffer");
        return result;
    }
    ComPtr<ID3D11ShaderResourceView> Structured(const void* data,unsigned count,unsigned stride)
    {
        auto buffer=Buffer(data,count*stride,D3D11_BIND_SHADER_RESOURCE,stride);
        ComPtr<ID3D11ShaderResourceView> result;
        HResult(device->CreateShaderResourceView(buffer.Get(),nullptr,&result),"Create structured SRV");
        return result;
    }
    void Update(ID3D11ShaderResourceView* view,const void* data)
    {
        ComPtr<ID3D11Resource> resource; view->GetResource(&resource);
        context->UpdateSubresource(resource.Get(),0,nullptr,data,0,0);
    }
    void VertexResource(unsigned slot,ID3D11ShaderResourceView* view) { context->VSSetShaderResources(slot,1,&view); }
    void PixelResource(unsigned slot,ID3D11ShaderResourceView* view) { context->PSSetShaderResources(slot,1,&view); }
    void Constants(unsigned slot,ID3D11Buffer* buffer,bool both=true)
    {
        if (both) context->VSSetConstantBuffers(slot,1,&buffer);
        context->PSSetConstantBuffers(slot,1,&buffer);
    }
    std::vector<float> Draw(unsigned instances)
    {
        const float zero[4]{}; context->ClearRenderTargetView(targetView.Get(),zero);
        context->DrawInstanced(3,instances,0,0); ++draws;
        context->CopyResource(staging.Get(),target.Get());
        D3D11_MAPPED_SUBRESOURCE mapped{};
        HResult(context->Map(staging.Get(),0,D3D11_MAP_READ,0,&mapped),"Read coverage");
        std::vector<float> alpha(Width*Height);
        for (unsigned y=0;y<Height;++y) {
            const auto* row=reinterpret_cast<const Float4*>(static_cast<const char*>(mapped.pData)+y*mapped.RowPitch);
            for (unsigned x=0;x<Width;++x) alpha[y*Width+x]=row[x].w;
        }
        context->Unmap(staging.Get(),0);
        return alpha;
    }
    std::vector<StreamVertex> Capture(unsigned instances)
    {
        std::vector<StreamVertex> result(instances*3);
        auto stream=Buffer(result.data(),static_cast<unsigned>(result.size()*sizeof(StreamVertex)),D3D11_BIND_STREAM_OUTPUT);
        auto* buffer=stream.Get(); unsigned offset=0;
        context->SOSetTargets(1,&buffer,&offset); context->GSSetShader(streamShader.Get(),nullptr,0);
        context->DrawInstanced(3,instances,0,0); ++draws;
        buffer=nullptr; context->SOSetTargets(1,&buffer,&offset); context->GSSetShader(nullptr,nullptr,0);
        D3D11_BUFFER_DESC descriptor{}; stream->GetDesc(&descriptor);
        descriptor.BindFlags=0; descriptor.Usage=D3D11_USAGE_STAGING; descriptor.CPUAccessFlags=D3D11_CPU_ACCESS_READ;
        ComPtr<ID3D11Buffer> read; HResult(device->CreateBuffer(&descriptor,nullptr,&read),"Create SO readback");
        context->CopyResource(read.Get(),stream.Get()); D3D11_MAPPED_SUBRESOURCE mapped{};
        HResult(context->Map(read.Get(),0,D3D11_MAP_READ,0,&mapped),"Read actual meshFlags");
        std::memcpy(result.data(),mapped.pData,result.size()*sizeof(StreamVertex)); context->Unmap(read.Get(),0);
        return result;
    }
};
unsigned Count(const std::vector<float>& alpha,float expected,const std::string& name)
{
    unsigned covered=0; bool valid=true;
    for (float value:alpha) {
        valid=valid && std::isfinite(value) && (value==0 || std::abs(value-expected)<1e-6f);
        covered+=value>0 ? 1u : 0u;
    }
    Check(valid,name+" finite independent alpha");
    return covered;
}
void SaveAlpha(const std::string& path,const std::vector<float>& alpha)
{
    std::ofstream file(path,std::ios::binary); file.write(reinterpret_cast<const char*>(alpha.data()),static_cast<std::streamsize>(alpha.size()*sizeof(float)));
    if (!file) throw std::runtime_error("Cannot save alpha image");
}
struct Geometry
{
    std::vector<Vertex> vertices;
    std::array<UInt4,12> triangles{};
    std::array<Vector,6> normals{{{1,0,0},{-1,0,0},{0,1,0},{0,-1,0},{0,0,1},{0,0,-1}}};
    Geometry()
    {
        constexpr float half=.7f;
        for (unsigned face=0;face<6;++face) {
            const auto n=normals[face];
            const auto u=Unit(Cross(std::abs(n.z)<.9f ? Vector{0,0,1} : Vector{0,1,0},n));
            const auto v=Cross(n,u), center=n*half;
            const std::array<Vector,4> corners{{center-u*half-v*half,center+u*half-v*half,center+u*half+v*half,center-u*half+v*half}};
            for (unsigned corner=0;corner<4;++corner)
                vertices.push_back({corners[corner],n,{float(corner==1||corner==2),float(corner>=2)},{u.x,u.y,u.z,1},{1,1,1,1}});
            const unsigned first=face*4;
            triangles[face*2]={first,first+1,first+2,0}; triangles[face*2+1]={first,first+2,first+3,0};
            Check(Dot(Cross(corners[1]-corners[0],corners[2]-corners[0]),n)>0,"Source CCW matches outward normal");
        }
    }
};
struct View { std::string name; std::array<float,16> matrix; Vector camera; };
View MakeView(const std::string& name,Vector direction,Vector center)
{
    const auto forward=Unit(direction)*-1;
    const auto right=Unit(Cross(forward,std::abs(forward.z)>.95f ? Vector{0,1,0} : Vector{0,0,1}));
    const auto up=Cross(right,forward);
    return {name,{right.x,right.y,right.z,0,up.x,up.y,up.z,0,forward.x,forward.y,forward.z,0,0,0,0,1},center-forward*8};
}
} // namespace

int main(int argc,char** argv) try
{
    if (argc!=4) throw std::runtime_error("usage: mesh_facing_probe shader-directory result-directory production|old-false");
    const std::string shaderDirectory=argv[1], directory=argv[2], mode=argv[3];
    if (mode!="production" && mode!="old-false") throw std::runtime_error("Invalid raster mode");
    Device gpu(shaderDirectory,mode=="old-false"); Geometry geometry;
    const Vector center{17,-9,31};
    std::vector<View> views{
        MakeView("plus-x",{1,0,0},center),MakeView("minus-x",{-1,0,0},center),
        MakeView("plus-y",{0,1,0},center),MakeView("minus-y",{0,-1,0},center),
        MakeView("plus-z",{0,0,1},center),MakeView("minus-z",{0,0,-1},center),
        MakeView("oblique",{.6f,-.8f,.5f},center)};
    // Rounded rotation rows from the supplied engine log, not an identity-camera substitute.
    View logged{"logged-engine",{.678575f,.734531f,0,0,-.082934f,.076616f,.993605f,0,-.729834f,.674236f,-.112908f,0,0,0,0,1},{}};
    logged.camera=center-Vector{logged.matrix[8],logged.matrix[9],logged.matrix[10]}*8;
    views.push_back(logged);
    std::vector<std::pair<std::string,Vector>> scales{{"identity",{1,1,1}}};
    for (unsigned mask=0;mask<8;++mask) scales.push_back({"sign-"+std::to_string(mask),{(mask&1)?-1.3f:1.3f,(mask&2)?-.8f:.8f,(mask&4)?-1.7f:1.7f}});

    std::array<Particle,2> particles{};
    for (unsigned i=0;i<2;++i) { particles[i].position=center; particles[i].life=.25f; particles[i].maxLife=1; particles[i].size=1; particles[i].color={1,1,1}; particles[i].emitter=i; }
    auto particleView=gpu.Structured(particles.data(),2,sizeof(Particle)); gpu.VertexResource(0,particleView.Get());
    const unsigned list[]{0,1}; auto listView=gpu.Structured(list,2,4); gpu.VertexResource(1,listView.Get());
    std::array<Render,2> renders{};
    for (unsigned i=0;i<2;++i) {
        for (auto& size:renders[i].sizes) size={i==0?1.f:1.6f,0,0,0};
        for (auto& color:renders[i].colors) color={1,1,1,1};
        renders[i].slots={0xffffffffu,i,i,1}; renders[i].uv={1,1,0,0}; renders[i].base={1,1,1,.75f};
        renders[i].parameters={0,1,0,0}; renders[i].textures={~0u,~0u,~0u,~0u};
    }
    auto renderView=gpu.Structured(renders.data(),2,sizeof(Render)); gpu.VertexResource(2,renderView.Get()); gpu.PixelResource(1,renderView.Get());
    const std::array<UInt4,4> publication{{{11,22,FrameIndex,41},{33,44,FrameIndex,1},{11,22,33,44},{FrameIndex,41,14,0}}};
    auto publicationBuffer=gpu.Buffer(publication.data(),sizeof(publication),D3D11_BIND_CONSTANT_BUFFER); gpu.Constants(4,publicationBuffer.Get());
    Frame frame{}; frame.index=FrameIndex;
    // Positive X/Y perspective and +Z forward. This is not an orthographic or identity projection.
    constexpr float nearPlane=.1f,farPlane=100;
    frame.projection[0]=frame.projection[5]=1.4f;
    frame.projection[10]=farPlane/(farPlane-nearPlane); frame.projection[11]=-nearPlane*farPlane/(farPlane-nearPlane); frame.projection[14]=1;
    auto frameBuffer=gpu.Buffer(&frame,sizeof(frame),D3D11_BIND_CONSTANT_BUFFER); gpu.Constants(1,frameBuffer.Get());
    std::vector<unsigned> neutral(16384,0);
    auto shared=gpu.Buffer(neutral.data(),65536,D3D11_BIND_CONSTANT_BUFFER), feature=gpu.Buffer(neutral.data(),65536,D3D11_BIND_CONSTANT_BUFFER);
    gpu.Constants(5,shared.Get(),false); gpu.Constants(6,feature.Get(),false);
    // Intentionally stale/disabled lighting publication: Unlit + alpha cannot mask the known lighting-frame bug.
    const UInt4 noLighting{0,99,0,0}; auto lighting=gpu.Buffer(&noLighting,sizeof(noLighting),D3D11_BIND_CONSTANT_BUFFER); gpu.Constants(8,lighting.Get(),false);
    auto vertexView=gpu.Structured(geometry.vertices.data(),static_cast<unsigned>(geometry.vertices.size()),sizeof(Vertex)); gpu.VertexResource(11,vertexView.Get());
    auto triangleView=gpu.Structured(geometry.triangles.data(),12,16); gpu.VertexResource(12,triangleView.Get());
    std::array<MeshEmitter,2> emitters{};
    emitters[0].mode={0,0,0,1}; emitters[0].states={0,1,0,0}; emitters[0].offset=emitters[0].orientation={0,0,0,1}; emitters[0].publication=publication[0];
    auto emitterView=gpu.Structured(emitters.data(),2,sizeof(MeshEmitter)); gpu.VertexResource(13,emitterView.Get());
    const MeshState state{{0,0,0,1},{0,0,0,1},{0,0,0},1}; auto stateView=gpu.Structured(&state,1,sizeof(state)); gpu.VertexResource(14,stateView.Get());
    const std::array<UInt4,2> drawRows{{{0,12,0,1},{0,0,0,0}}}; auto drawView=gpu.Structured(drawRows.data(),2,16); gpu.VertexResource(15,drawView.Get());
    Surface surface{{1,1,1,.5f},{0,0,0,0},{0,.5f,1,.04f},{1,0,1,1},{~0u,~0u,~0u,~0u},{~0u,~0u,~0u,~0u},{0,0,0,1}};
    auto surfaceView=gpu.Structured(&surface,1,sizeof(surface)); gpu.PixelResource(39,surfaceView.Get());
    std::array<Reference,14> references{};
    for (unsigned i=0;i<12;++i) references[i]={0,i}; references[12]={1,0}; references[13]={1,1};
    auto referenceView=gpu.Structured(references.data(),14,sizeof(Reference)); gpu.VertexResource(10,referenceView.Get());
    std::ofstream cases(directory+"/coverage.csv"), matrices(directory+"/matrices.csv"), stream(directory+"/vs-output.csv"), legacy(directory+"/legacy.csv");
    std::ofstream billboardMasks(directory+"/billboard-masks.u8",std::ios::binary);
    if (!cases || !matrices || !stream || !legacy || !billboardMasks) throw std::runtime_error("Cannot open evidence files");
    cases << "scene,view,scale,sx,sy,sz,mirror,face,outward_dot_to_camera,near,single_pixels,double_pixels\n";
    matrices << "view,determinant,camera_x,camera_y,camera_z"; for (unsigned i=0;i<16;++i) matrices << ",v" << i; for (unsigned i=0;i<16;++i) matrices << ",p" << i; matrices << '\n';
    stream << "scene,vertex,clip_x,clip_y,clip_z,clip_w,nx,ny,nz,mesh,mirror\n";
    legacy << "scene,baseline_pixels,mixed_pixels,mesh_pixels,identical_billboard_mask\n";
    cases << std::setprecision(9); matrices << std::setprecision(9); stream << std::setprecision(9);
    unsigned scenes=0,faceCases=0,nearCases=0,farCases=0,legacyCases=0;
    for (const auto& view:views) {
        const float determinant=Determinant(view.matrix.data());
        Check(std::abs(determinant+1)<4e-6f,view.name+" engine-handed determinant -1");
        std::copy(view.matrix.begin(),view.matrix.end(),frame.view);
        // Translation is already removed by the production VS. Rotation inverse is its transpose.
        for (unsigned row=0;row<4;++row) for (unsigned column=0;column<4;++column) frame.inverseView[row*4+column]=frame.view[column*4+row];
        frame.camera={view.camera.x,view.camera.y,view.camera.z,0};
        gpu.context->UpdateSubresource(frameBuffer.Get(),0,nullptr,&frame,0,0);
        matrices << view.name << ',' << determinant << ',' << view.camera.x << ',' << view.camera.y << ',' << view.camera.z;
        for (float value:frame.view) matrices << ',' << value; for (float value:frame.projection) matrices << ',' << value; matrices << '\n';
        for (const auto& scaleCase:scales) {
            const auto scale=scaleCase.second; const bool mirrored=scale.x*scale.y*scale.z<0;
            const auto label=view.name+"/"+scaleCase.first; ++scenes;
            emitters[0].scale={scale.x,scale.y,scale.z,0}; gpu.Update(emitterView.Get(),emitters.data());
            particles[0].position=center; particles[1].position=center; gpu.Update(particleView.Get(),particles.data());
            for (unsigned i=0;i<12;++i) references[i]={0,i}; references[12]={1,0}; references[13]={1,1}; gpu.Update(referenceView.Get(),references.data());
            const auto output=gpu.Capture(12);
            for (unsigned i=0;i<output.size();++i) {
                const auto& value=output[i]; const auto expected=Unit(Divide(geometry.normals[i/6],scale));
                Check(value.flags[0]==1 && value.flags[1]==unsigned(mirrored),label+" real VS meshFlags vertex="+std::to_string(i));
                Check(std::abs(value.normal.x-expected.x)<2e-5f && std::abs(value.normal.y-expected.y)<2e-5f && std::abs(value.normal.z-expected.z)<2e-5f,label+" real VS outward inverse-scale normal");
                Check(std::isfinite(value.clip[0]) && std::isfinite(value.clip[1]) && value.clip[3]>0 && value.clip[2]>0 && value.clip[2]<value.clip[3],label+" real VS perspective position");
                stream << scenes << ',' << i; for (float c:value.clip) stream << ',' << c;
                stream << ',' << value.normal.x << ',' << value.normal.y << ',' << value.normal.z << ',' << value.flags[0] << ',' << value.flags[1] << '\n';
            }
            for (unsigned face=0;face<6;++face) {
                references[0]={0,face*2}; references[1]={0,face*2+1}; gpu.Update(referenceView.Get(),references.data());
                const auto normal=Unit(Divide(geometry.normals[face],scale));
                const auto faceCenter=center+Scale(geometry.normals[face]*.7f,scale);
                const float facing=Dot(normal,view.camera-faceCenter); const bool isNear=facing>0;
                Check(std::abs(facing)>1e-4f,label+" non-edge-on oracle");
                surface.channels.w=1; gpu.Update(surfaceView.Get(),&surface); const auto single=gpu.Draw(2);
                surface.channels.w=3; gpu.Update(surfaceView.Get(),&surface); const auto both=gpu.Draw(2);
                const auto singleCount=Count(single,.5f,label+" single"), bothCount=Count(both,.5f,label+" DoubleSided");
                Check(bothCount>=4,label+" explicit DoubleSided both orientations face="+std::to_string(face));
                // SAME assertion for the extracted production state and old-FALSE negative run.
                Check(isNear ? singleCount==bothCount : singleCount==0,label+" SINGLE_SIDED_COVERAGE face="+std::to_string(face)+" near="+std::to_string(isNear)+" actual="+std::to_string(singleCount)+" double="+std::to_string(bothCount),true);
                cases << scenes << ',' << view.name << ',' << scaleCase.first << ',' << scale.x << ',' << scale.y << ',' << scale.z << ',' << mirrored << ',' << face << ',' << facing << ',' << isNear << ',' << singleCount << ',' << bothCount << '\n';
                ++faceCases; if (isNear) ++nearCases; else ++farCases;
                if (scenes==1 && face<2) { SaveAlpha(directory+"/face-"+std::to_string(face)+"-single-alpha.f32",single); SaveAlpha(directory+"/face-"+std::to_string(face)+"-double-alpha.f32",both); }
            }
            // Both branches use one actual draw and the same extracted CullNone rasterizer.
            const Vector right{frame.view[0],frame.view[1],frame.view[2]};
            particles[0].position=center-right*1.8f; particles[1].position=center+right*1.8f; gpu.Update(particleView.Get(),particles.data());
            references[0]={1,0}; references[1]={1,1}; gpu.Update(referenceView.Get(),references.data());
            const auto billboard=gpu.Draw(2); const auto billboardCount=Count(billboard,.75f,label+" billboard only");
            // Keep every pixel for an exact old/new raster-state comparison by the runner.
            std::vector<unsigned char> mask(billboard.size());
            std::transform(billboard.begin(),billboard.end(),mask.begin(),[](float alpha){return static_cast<unsigned char>(alpha>0);});
            billboardMasks.write(reinterpret_cast<const char*>(mask.data()),static_cast<std::streamsize>(mask.size()));
            if (!billboardMasks) throw std::runtime_error("Cannot save billboard masks");
            for (unsigned i=0;i<12;++i) references[i]={0,i}; references[12]={1,0}; references[13]={1,1}; gpu.Update(referenceView.Get(),references.data());
            surface.channels.w=1; gpu.Update(surfaceView.Get(),&surface);
            const auto mixed=gpu.Draw(14); unsigned legacyPixels=0,meshPixels=0; bool sameMask=true,valid=true;
            for (unsigned i=0;i<mixed.size();++i) {
                const bool isBillboard=std::abs(mixed[i]-.75f)<1e-6f;
                const bool isMesh=std::abs(mixed[i]-.5f)<1e-6f;
                legacyPixels+=unsigned(isBillboard); meshPixels+=unsigned(isMesh);
                sameMask=sameMask && (isBillboard==(billboard[i]>0));
                valid=valid && std::isfinite(mixed[i]) && (mixed[i]==0 || isBillboard || isMesh);
            }
            Check(billboardCount>32,label+" legacy baseline coverage");
            Check(sameMask && legacyPixels==billboardCount,label+" legacy same-draw mask unchanged by mesh path");
            Check(meshPixels>32 && valid,label+" same-draw Mesh and Billboard both covered");
            legacy << scenes << ',' << billboardCount << ',' << legacyPixels << ',' << meshPixels << ',' << sameMask << '\n'; ++legacyCases;
            if (scenes==1) SaveAlpha(directory+"/mixed-alpha.f32",mixed);
        }
    }
    Check(nearCases>0 && farCases>0,"Both near and far orientations actually exercised");
    std::ofstream summary(directory+"/summary.json");
    summary << "{\n  \"mode\": \"" << mode << "\",\n  \"pass\": " << (failures?"false":"true")
            << ",\n  \"views\": " << views.size() << ",\n  \"scaleCases\": " << scales.size() << ",\n  \"scenes\": " << scenes
            << ",\n  \"faceCases\": " << faceCases << ",\n  \"nearCases\": " << nearCases << ",\n  \"farCases\": " << farCases
            << ",\n  \"legacyCases\": " << legacyCases << ",\n  \"draws\": " << draws << ",\n  \"assertions\": " << assertions
            << ",\n  \"failures\": " << failures << ",\n  \"coverageFailures\": " << coverageFailures << "\n}\n";
    if (!summary) throw std::runtime_error("Cannot save summary");
    std::cout << "MESH_FACING_WARP=" << (failures?"FAIL":"PASS") << " mode=" << mode << " scenes=" << scenes
              << " face_cases=" << faceCases << " near=" << nearCases << " far=" << farCases << " legacy_cases=" << legacyCases
              << " draws=" << draws << " assertions=" << assertions << " failures=" << failures << " coverage_failures=" << coverageFailures << '\n';
    return failures?2:0;
}
catch (const std::exception& error) { std::cerr << "SETUP_OR_EXECUTION_ERROR " << error.what() << '\n'; return 3; }
