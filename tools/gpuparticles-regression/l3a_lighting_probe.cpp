// WARP test of the actual gather, independent CPU SH/DALC oracle.
#define NOMINMAX
#include <d3d11.h>
#include <d3dcompiler.h>
#include <wrl/client.h>
#include <array>
#include <vector>
#include <fstream>
#include <iterator>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <stdexcept>
#include <string>
using Microsoft::WRL::ComPtr;
using V = std::array<float,4>;
static void Check(HRESULT h) { if (FAILED(h)) throw std::runtime_error("D3D failure " + std::to_string(h)); }
static float SH(V s, float z) {
    if (s[0] == 0) return 0;
    const float pi=3.14159265358979323846f;
    float len=std::sqrt(s[1]*s[1]+s[2]*s[2]+s[3]*s[3]);
    float ratio=std::fabs((-s[3]*s[3]-s[1]*s[1]+s[2]*s[2])/len)/s[0];
    float f=s[2]/len*z;
    return std::fmax(0.f, s[0]*.88622692545f+s[2]*1.02332670795f*z+.25f*s[0]*(.08f*ratio+.6f*ratio*ratio)*std::sqrt(5.f/(16*pi))*(3*f*f-1))/pi;
}
int main(int argc,char** argv) try {
    if(argc<2 || argc>3) return 2;
    const bool withSkylighting=argc==2;
    std::ifstream in(argv[1],std::ios::binary); std::vector<char> code((std::istreambuf_iterator<char>(in)),{});
    if(code.empty()) throw std::runtime_error("missing shader");
    ComPtr<ID3D11ShaderReflection> reflect; Check(D3DReflect(code.data(),code.size(),IID_PPV_ARGS(&reflect)));
    ComPtr<ID3D11Device> dev; ComPtr<ID3D11DeviceContext> ctx;
    Check(D3D11CreateDevice(nullptr,D3D_DRIVER_TYPE_WARP,nullptr,0,nullptr,0,D3D11_SDK_VERSION,&dev,nullptr,&ctx));
    ComPtr<ID3D11ComputeShader> shader; Check(dev->CreateComputeShader(code.data(),code.size(),nullptr,&shader)); ctx->CSSetShader(shader.Get(),nullptr,0);
    std::array<std::vector<unsigned>,2> words = {std::vector<unsigned>(4096),std::vector<unsigned>(4096)};
    std::array<ComPtr<ID3D11Buffer>,2> cb;
    for(auto& b:cb) { D3D11_BUFFER_DESC d{}; d.ByteWidth=16384; d.BindFlags=D3D11_BIND_CONSTANT_BUFFER; Check(dev->CreateBuffer(&d,nullptr,&b)); }
    ID3D11Buffer* ptrs[]={cb[0].Get(),cb[1].Get()}; ctx->CSSetConstantBuffers(5,2,ptrs);
    auto offset=[&](int block,const char* name,const char* member="") {
        ID3D11ShaderReflectionConstantBuffer* b=nullptr;
        D3D11_SHADER_DESC shaderDesc{}; Check(reflect->GetDesc(&shaderDesc));
        for(unsigned k=0;k<shaderDesc.ConstantBuffers;k++) {
            auto* candidate=reflect->GetConstantBufferByIndex(k); D3D11_SHADER_BUFFER_DESC desc{}; Check(candidate->GetDesc(&desc));
            if(std::string(desc.Name).find(block?"FeatureData":"SharedData")!=std::string::npos) {b=candidate;break;}
        }
        if(!b) throw std::runtime_error("missing reflected constant block");
        D3D11_SHADER_BUFFER_DESC bd{}; Check(b->GetDesc(&bd));
        for(unsigned i=0;i<bd.Variables;i++) {
            auto* var=b->GetVariableByIndex(i); D3D11_SHADER_VARIABLE_DESC vd{}; Check(var->GetDesc(&vd));
            if(std::string(vd.Name).find(name)==std::string::npos) continue;
            if(!*member) return vd.StartOffset/4;
            auto* type=var->GetType(); D3D11_SHADER_TYPE_DESC td{}; Check(type->GetDesc(&td));
            for(unsigned j=0;j<td.Members;j++) if(std::string(type->GetMemberTypeName(j))==member) {
                D3D11_SHADER_TYPE_DESC md{}; Check(type->GetMemberTypeByIndex(j)->GetDesc(&md)); return (vd.StartOffset+md.Offset)/4;
            }
        }
        throw std::runtime_error(std::string("reflection missing ")+name+"."+member);
    };
    auto setf=[&](int b,unsigned off,float value) { std::memcpy(&words[b][off],&value,4); };
    auto setting=[&](const char* m,float value) {setf(1,offset(1,"iblSettings",m),value);};
    auto modeOff=offset(1,"iblSettings","DALCMode"), enableOff=offset(1,"iblSettings","EnableIBL");
    auto interiorOff=offset(0,"InInterior"), ambientOff=offset(0,"AmbientSHR");
    for(unsigned c=0;c<3;c++) setf(0,ambientOff+4*c, float(c+2));
    setting("EnvIBLScale",1.3f); setting("SkyIBLScale",.7f); setting("EnvIBLSaturation",1); setting("SkyIBLSaturation",1); setting("DALCAmount",.4f);
    std::array<V,3> env={V{2,.1f,.3f,.2f},V{3,.3f,.5f,.1f},V{4,.2f,.4f,.3f}};
    std::array<V,3> sky={V{1,.2f,.1f,.15f},V{2,.1f,.4f,.2f},V{3,.2f,.2f,.1f}}, black{};
    auto texture=[&](const std::array<V,3>& data) {
        D3D11_TEXTURE2D_DESC d{}; d.Width=3;d.Height=1;d.MipLevels=1;d.ArraySize=1;d.Format=DXGI_FORMAT_R32G32B32A32_FLOAT;d.SampleDesc.Count=1;d.BindFlags=D3D11_BIND_SHADER_RESOURCE;
        D3D11_SUBRESOURCE_DATA init{data.data(),48,0}; ComPtr<ID3D11Texture2D> t;Check(dev->CreateTexture2D(&d,&init,&t));ComPtr<ID3D11ShaderResourceView> v;Check(dev->CreateShaderResourceView(t.Get(),nullptr,&v));return v;
    };
    auto ev=texture(env),sv=texture(sky),bv=texture(black);
    D3D11_BUFFER_DESC outd{};outd.ByteWidth=96;outd.BindFlags=D3D11_BIND_UNORDERED_ACCESS;outd.MiscFlags=D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;outd.StructureByteStride=16;
    ComPtr<ID3D11Buffer> out,read;Check(dev->CreateBuffer(&outd,nullptr,&out));ComPtr<ID3D11UnorderedAccessView> uav;Check(dev->CreateUnorderedAccessView(out.Get(),nullptr,&uav));
    outd.BindFlags=0;outd.MiscFlags=0;outd.Usage=D3D11_USAGE_STAGING;outd.CPUAccessFlags=D3D11_CPU_ACCESS_READ;Check(dev->CreateBuffer(&outd,nullptr,&read));ID3D11UnorderedAccessView* u=uav.Get();ctx->CSSetUnorderedAccessViews(0,1,&u,nullptr);
    unsigned failed=0,cases=0;
    for(unsigned mode=0;mode<4;mode++) for(float visibility:{0.f,.35f,1.f}) for(unsigned scenario=0;scenario<7;scenario++) {
        // on, off, missing env, missing sky, valid black, interior, no inputs
        bool indoor=scenario==5, enabled=scenario!=1, haveEnv=scenario!=2&&scenario!=6,haveSky=scenario!=3&&scenario!=6,isBlack=scenario==4;
        words[1][modeOff]=mode;words[1][enableOff]=enabled;words[0][interiorOff]=indoor;
        setf(1,offset(1,"skylightingSettings","MinDiffuseVisibility"),visibility);
        for(int b=0;b<2;b++)ctx->UpdateSubresource(cb[b].Get(),0,nullptr,words[b].data(),0,0);
        ID3D11ShaderResourceView* views[]={haveEnv?(isBlack?bv.Get():ev.Get()):nullptr,haveSky?(isBlack?bv.Get():sv.Get()):nullptr};ctx->CSSetShaderResources(14,2,views);
        ctx->Dispatch(1,1,1);ctx->CopyResource(read.Get(),out.Get());D3D11_MAPPED_SUBRESOURCE mapped{};Check(ctx->Map(read.Get(),0,D3D11_MAP_READ,0,&mapped));std::array<V,6> result;std::memcpy(result.data(),mapped.pData,96);ctx->Unmap(read.Get(),0);
        float v=(indoor || !withSkylighting)?1:visibility;
        bool use=enabled&&(mode>=2||haveEnv)&&(indoor||haveSky);
        float dlum=(2*.2126f+3*.7152f+4*.0722f)*.28209479177f;
        float elum=SH(env[0],0)*.2126f+SH(env[1],0)*.7152f+SH(env[2],0)*.0722f;
        bool ok=true;
        for(unsigned c=0;c<3;c++) {
            float dalc=(c+2)*.28209479177f, expected=dalc*v;
            if(use) {
                float base=dalc*.4f, skyl=indoor||isBlack?0:SH(sky[c],-1)*.7f*v;
                if(mode<2) {
                    float ratio=mode==1?dalc/std::fmax(isBlack?0:SH(env[c],0),.001f):(isBlack?1:dlum/elum);
                    base=isBlack?0:SH(env[c],-1)*1.3f*(1+.4f*(ratio-1));
                } else if(mode==3)base*=v;
                expected=base+skyl;
            }
            auto close=[](float a,float b){return std::isfinite(a)&&std::fabs(a-b)<.0004f;};
            ok &= close(result[0][c],expected)&&close(result[1][c],expected)&&close(result[2][c],(.2f+.1f*c))&&close(result[3][c],(.2f+.1f*c)*(expected+.5f));
            const float mixedAddition[3]={.6f,.575f,.55f};
            ok &= close(result[5][c],(.2f+.1f*c)*(.8f+.4f*(expected+mixedAddition[c])));
            if(!close(result[0][c],expected))std::printf("mode=%u vis=%.2f scenario=%u channel=%u got=%.6f expected=%.6f\n",mode,visibility,scenario,c,result[0][c],expected);
        }
        ok &= result[2][3]==.6f&&result[3][3]==.6f&&result[5][3]==.6f;
        failed+=!ok;cases++;
    }
    std::printf("L3A_CASES=%u L3A_FAILED=%u\n",cases,failed);return failed?1:0;
} catch(const std::exception& e) {std::printf("ERROR: %s\n",e.what());return 2;}
