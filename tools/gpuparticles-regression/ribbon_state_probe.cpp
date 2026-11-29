#define NOMINMAX
#include <d3d11.h>
#include <d3d11sdklayers.h>
#include <d3dcompiler.h>
#include <wrl/client.h>
#include <array>
#include <cstring>
#include <iostream>
#include <string>
#include <stdexcept>
#include <vector>
#include "GPUParticlesCrossBindings.h"
#include "GPUParticlesMeshSurfaceBindings.h"
#include "GPUParticlesRibbonBindings.h"
#include "GPUParticlesRibbonRenderBindings.h"
#include "GPUParticlesTransmittanceBindings.h"
#include "GPUParticlesUpdateBindings.h"
using Microsoft::WRL::ComPtr;
static unsigned checks=0;
static void HR(HRESULT value){if(FAILED(value))throw std::runtime_error("D3D HRESULT "+std::to_string(static_cast<unsigned>(value)));}
static void Check(bool value,const char* message){++checks;if(!value)throw std::runtime_error(message);}

struct BufferViews
{
	ComPtr<ID3D11Buffer> resource;
	ComPtr<ID3D11ShaderResourceView> read;
	ComPtr<ID3D11UnorderedAccessView> write;
};

static BufferViews CreateViews(ID3D11Device* device, UINT flags = 0)
{
	D3D11_BUFFER_DESC desc{};
	desc.ByteWidth = 64;
	desc.StructureByteStride = sizeof(UINT);
	desc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
	desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
	BufferViews result;
	HR(device->CreateBuffer(&desc, nullptr, &result.resource));
	HR(device->CreateShaderResourceView(result.resource.Get(), nullptr, &result.read));
	D3D11_UNORDERED_ACCESS_VIEW_DESC view{};
	view.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
	view.Buffer.NumElements = desc.ByteWidth / desc.StructureByteStride;
	view.Buffer.Flags = flags;
	HR(device->CreateUnorderedAccessView(result.resource.Get(), &view, &result.write));
	return result;
}

static UINT ReadCounter(ID3D11Device* device, ID3D11DeviceContext* context, ID3D11UnorderedAccessView* view)
{
	D3D11_BUFFER_DESC desc{};
	desc.ByteWidth = sizeof(UINT);
	ComPtr<ID3D11Buffer> copy, staging;
	HR(device->CreateBuffer(&desc, nullptr, &copy));
	desc.Usage = D3D11_USAGE_STAGING;
	desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
	HR(device->CreateBuffer(&desc, nullptr, &staging));
	context->CopyStructureCount(copy.Get(), 0, view);
	context->CopyResource(staging.Get(), copy.Get());
	D3D11_MAPPED_SUBRESOURCE mapped{};
	HR(context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped));
	UINT count = *static_cast<const UINT*>(mapped.pData);
	context->Unmap(staging.Get(), 0);
	return count;
}

static void SetHighReads(ID3D11DeviceContext* context, ID3D11ShaderResourceView* view)
{
	context->VSSetShaderResources(127, 1, &view);
	context->HSSetShaderResources(125, 1, &view);
	context->DSSetShaderResources(123, 1, &view);
	context->GSSetShaderResources(121, 1, &view);
	context->PSSetShaderResources(119, 1, &view);
	context->CSSetShaderResources(117, 1, &view);
}

static void CheckRead(ID3D11DeviceContext* context, auto getter, UINT slot, ID3D11ShaderResourceView* expected, const char* message)
{
	ComPtr<ID3D11ShaderResourceView> actual;
	(context->*getter)(slot, 1, &actual);
	Check(actual.Get() == expected, message);
}

static void CheckHighReads(ID3D11DeviceContext* context, ID3D11ShaderResourceView* expected, const char* message)
{
	CheckRead(context, &ID3D11DeviceContext::VSGetShaderResources, 127, expected, message);
	CheckRead(context, &ID3D11DeviceContext::HSGetShaderResources, 125, expected, message);
	CheckRead(context, &ID3D11DeviceContext::DSGetShaderResources, 123, expected, message);
	CheckRead(context, &ID3D11DeviceContext::GSGetShaderResources, 121, expected, message);
	CheckRead(context, &ID3D11DeviceContext::PSGetShaderResources, 119, expected, message);
	CheckRead(context, &ID3D11DeviceContext::CSGetShaderResources, 117, expected, message);
}

static void CheckWrite(ID3D11Device* device, ID3D11DeviceContext* context, bool pixel, UINT slot, ID3D11UnorderedAccessView* expected, UINT counter)
{
	ComPtr<ID3D11UnorderedAccessView> view;
	if (pixel)
		context->OMGetRenderTargetsAndUnorderedAccessViews(0, nullptr, nullptr, slot, 1, &view);
	else
		context->CSGetUnorderedAccessViews(slot, 1, &view);
	Check(view.Get() == expected, pixel ? "OM UAV identity" : "CS UAV identity");
	if (view)
		Check(ReadCounter(device, context, view.Get()) == counter, pixel ? "OM UAV hidden counter" : "CS UAV hidden counter");
}

static void CheckUpdateAndL4(ID3D11Device* device, ID3D11DeviceContext* context, ID3D11ComputeShader* shader, ID3D11ClassInstance* instance)
{
	const auto owned = CreateViews(device), scratch = CreateViews(device);
	const auto previousCS = CreateViews(device, D3D11_BUFFER_UAV_FLAG_COUNTER);
	const auto previousOM = CreateViews(device, D3D11_BUFFER_UAV_FLAG_APPEND);
	auto* read = owned.read.Get();
	auto* write = owned.write.Get();
	auto* otherRead = scratch.read.Get();
	auto* oldCS = previousCS.write.Get();
	auto* oldOM = previousOM.write.Get();
	const UINT csCount = 5, omCount = 7;
	D3D11_BUFFER_DESC cbDesc{};
	cbDesc.ByteWidth = 16;
	cbDesc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
	ComPtr<ID3D11Buffer> constants;
	HR(device->CreateBuffer(&cbDesc, nullptr, &constants));
	auto* oldCB = constants.Get();
	ID3D11Buffer* emptyCB = nullptr;
	context->CSSetConstantBuffers(2, 1, &oldCB);
	context->CSSetUnorderedAccessViews(3, 1, &oldCS, &csCount);
	context->CSSetShader(shader, &instance, 1);
	context->CSSetShaderResources(0, 1, &read);
	context->PSSetShaderResources(126, 1, &read);
	SetHighReads(context, read);
	{
		GPUParticlesFrame::UpdateBindings guard(context, { nullptr, nullptr, nullptr, owned.resource.Get() });
		CheckHighReads(context, read, "Update leaves aliases bound until the write");
		context->CSSetUnorderedAccessViews(3, 1, &write, nullptr);
		CheckHighReads(context, nullptr, "D3D implicitly unbinds Update aliases");
		context->CSSetConstantBuffers(2, 1, &emptyCB);
		context->CSSetShader(nullptr, nullptr, 0);
	}
	CheckHighReads(context, read, "Update restores the fourth output's aliases");
	CheckRead(context, &ID3D11DeviceContext::CSGetShaderResources, 0, read, "Update restores CS t0");
	CheckRead(context, &ID3D11DeviceContext::PSGetShaderResources, 126, read, "Update restores multiple matching slots in one stage");
	ComPtr<ID3D11Buffer> restoredCB;
	context->CSGetConstantBuffers(2, 1, &restoredCB);
	Check(restoredCB.Get() == oldCB, "Update restores CS b2");
	CheckWrite(device, context, false, 3, oldCS, csCount);
	ComPtr<ID3D11ComputeShader> restoredShader;
	ComPtr<ID3D11ClassInstance> restoredInstance;
	UINT instances = 1;
	context->CSGetShader(&restoredShader, &restoredInstance, &instances);
	Check(restoredShader.Get() == shader && instances == 1 && restoredInstance.Get() == instance, "Update restores actual CS class instance");
	context->ClearState();

	SetHighReads(context, read);
	context->PSSetShaderResources(0, 1, &read);
	context->CSSetUnorderedAccessViews(5, 1, &oldCS, &csCount);
	context->OMSetRenderTargetsAndUnorderedAccessViews(0, nullptr, nullptr, 6, 1, &oldOM, &omCount);
	struct Unwind {};
	try {
		GPUParticlesTransmittance::Bindings guard(context, { owned.resource.Get(), scratch.resource.Get() });
		CheckHighReads(context, nullptr, "L4 explicitly unbinds all six aliases before binding writes");
		CheckRead(context, &ID3D11DeviceContext::PSGetShaderResources, 0, nullptr, "L4 clears PS t0 even when it is also an alias");
		CheckWrite(device, context, false, 5, nullptr, 0);
		CheckWrite(device, context, true, 6, nullptr, 0);
		context->PSSetShaderResources(23, 1, &otherRead);
		context->VSSetShaderResources(4, 1, &otherRead);
		context->HSSetShaderResources(126, 1, &otherRead);  // Not part of the L4 window.
		context->CSSetUnorderedAccessViews(0, 1, &write, nullptr);
		throw Unwind{};
	} catch (const Unwind&) {}
	CheckHighReads(context, read, "L4 restores all six aliases on unwind");
	CheckRead(context, &ID3D11DeviceContext::PSGetShaderResources, 0, read, "L4 restores PS t0 alias");
	CheckRead(context, &ID3D11DeviceContext::PSGetShaderResources, 23, nullptr, "L4 restores originally null PS t23");
	CheckRead(context, &ID3D11DeviceContext::VSGetShaderResources, 4, nullptr, "L4 restores originally null VS t4");
	CheckRead(context, &ID3D11DeviceContext::HSGetShaderResources, 126, otherRead, "L4 must not reset an untouched, nonalias slot");
	CheckWrite(device, context, false, 5, oldCS, csCount);
	CheckWrite(device, context, true, 6, oldOM, omCount);

	ID3D11UnorderedAccessView* writes[]{ scratch.write.Get(), nullptr, oldOM };
	const UINT keep[]{ UINT(-1), UINT(-1), UINT(-1) };
	context->OMSetRenderTargetsAndUnorderedAccessViews(0, nullptr, nullptr, 4, 3, writes, keep);
	GPUParticlesTransmittance::Bindings::Detach(context, { owned.resource.Get(), scratch.resource.Get() });
	CheckHighReads(context, nullptr, "L4 detaches retired high-slot SRV aliases");
	CheckRead(context, &ID3D11DeviceContext::PSGetShaderResources, 0, nullptr, "L4 detaches retired PS t0");
	CheckWrite(device, context, true, 4, nullptr, 0);
	CheckWrite(device, context, false, 5, oldCS, csCount);
	CheckWrite(device, context, true, 6, oldOM, omCount);
	context->ClearState();
}

static void CheckNativeSurface(ID3D11Device* device, ID3D11DeviceContext* context)
{
	const auto reads = CreateViews(device);
	const auto compute = CreateViews(device, D3D11_BUFFER_UAV_FLAG_COUNTER);
	const auto pixel = CreateViews(device, D3D11_BUFFER_UAV_FLAG_APPEND);
	D3D11_TEXTURE2D_DESC desc{};
	desc.Width = desc.Height = 4;
	desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
	desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
	desc.BindFlags = D3D11_BIND_RENDER_TARGET;
	ComPtr<ID3D11Texture2D> rtTexture;
	ComPtr<ID3D11RenderTargetView> target;
	HR(device->CreateTexture2D(&desc, nullptr, &rtTexture));
	HR(device->CreateRenderTargetView(rtTexture.Get(), nullptr, &target));
	ID3D11RenderTargetView* rt[]{ nullptr, nullptr, target.Get() };
	auto* read = reads.read.Get();
	auto* cs = compute.write.Get();
	auto* om = pixel.write.Get();
	const UINT csCount = 11, omCount = 9;
	const UINT last = device->GetFeatureLevel() >= D3D_FEATURE_LEVEL_11_1 ? 63u : 7u;
	SetHighReads(context, read);
	context->PSSetShaderResources(15, 1, &read);
	context->CSSetShaderResources(1, 1, &read);
	context->CSSetUnorderedAccessViews(last, 1, &cs, &csCount);
	context->OMSetRenderTargetsAndUnorderedAccessViews(3, rt, nullptr, last - 1, 1, &om, &omCount);
	{
		GPUParticlesMesh::NativeSurface::Bindings guard(context);
		CheckHighReads(context, nullptr, "Native Surface clears every stage before writes");
		CheckRead(context, &ID3D11DeviceContext::PSGetShaderResources, 15, nullptr, "Native Surface clears shared PS prefix");
		CheckRead(context, &ID3D11DeviceContext::CSGetShaderResources, 1, nullptr, "Native Surface clears shared CS prefix");
		CheckWrite(device, context, false, last, nullptr, 0);
		CheckWrite(device, context, true, last - 1, nullptr, 0);
		auto* output = reads.write.Get();
		context->CSSetUnorderedAccessViews(0, 1, &output, nullptr);
		guard.Restore();
		CheckHighReads(context, read, "Native Surface restores bulk SRVs after clearing writes");
		CheckRead(context, &ID3D11DeviceContext::PSGetShaderResources, 15, read, "Native Surface restores transferred PS prefix");
		CheckRead(context, &ID3D11DeviceContext::CSGetShaderResources, 1, read, "Native Surface restores transferred CS prefix");
		ID3D11ShaderResourceView* empty = nullptr;
		context->CSSetShaderResources(1, 1, &empty);
	}
	CheckRead(context, &ID3D11DeviceContext::CSGetShaderResources, 1, nullptr, "Native Surface destructor does not replay explicit Restore");
	CheckWrite(device, context, false, 0, nullptr, 0);
	CheckWrite(device, context, false, last, cs, csCount);
	CheckWrite(device, context, true, last - 1, om, omCount);
	ID3D11RenderTargetView* restored[3]{};
	context->OMGetRenderTargets(3, restored, nullptr);
	const bool targetsMatch = restored[0] == nullptr && restored[1] == nullptr && restored[2] == target.Get();
	for (auto* view : restored)
		if (view)
			view->Release();
	Check(targetsMatch, "Native Surface retains holes in the original RTV prefix");
	context->ClearState();
	std::cout << "NATIVE_SURFACE_BINDINGS=PASS UAV_SLOTS=" << last + 1 << '\n';
}

int main()try{
 ComPtr<ID3D11Device> device;ComPtr<ID3D11DeviceContext> context;HR(D3D11CreateDevice(nullptr,D3D_DRIVER_TYPE_WARP,nullptr,D3D11_CREATE_DEVICE_DEBUG,nullptr,0,D3D11_SDK_VERSION,&device,nullptr,&context));ComPtr<ID3D11InfoQueue> info;HR(device.As(&info));
 const char* common="interface Operation {float4 Apply();};class Concrete:Operation{float4 value;float4 Apply(){return value;}};Concrete concrete;Operation operation;struct Vertex{float4 position:SV_POSITION;};";
 auto compile=[&](const char* text,const char* profile){std::string source=std::string(common)+text;ComPtr<ID3DBlob> code,error;auto hr=D3DCompile(source.data(),source.size(),"state-dynamic",nullptr,nullptr,"main",profile,D3DCOMPILE_OPTIMIZATION_LEVEL3|D3DCOMPILE_ENABLE_STRICTNESS,0,&code,&error);if(FAILED(hr)&&error)std::cerr<<static_cast<const char*>(error->GetBufferPointer());HR(hr);return code;};
 auto gcode=compile("[maxvertexcount(1)]void main(point Vertex input[1],inout PointStream<Vertex> stream){Vertex v=input[0];v.position+=operation.Apply();stream.Append(v);}","gs_5_0");
 auto hcode=compile("struct Patch{float edge[4]:SV_TessFactor;float inside[2]:SV_InsideTessFactor;};Patch constants(InputPatch<Vertex,4> patch){Patch p;p.edge[0]=p.edge[1]=p.edge[2]=p.edge[3]=1;p.inside[0]=p.inside[1]=1;return p;}[domain(\"quad\")][partitioning(\"integer\")][outputtopology(\"triangle_cw\")][outputcontrolpoints(4)][patchconstantfunc(\"constants\")]Vertex main(InputPatch<Vertex,4> input,uint id:SV_OutputControlPointID){Vertex v=input[id];v.position+=operation.Apply();return v;}","hs_5_0");
 auto dcode=compile("struct Patch{float edge[4]:SV_TessFactor;float inside[2]:SV_InsideTessFactor;};[domain(\"quad\")]Vertex main(Patch patch,float2 uv:SV_DomainLocation,const OutputPatch<Vertex,4> input){Vertex v=input[0];v.position+=operation.Apply()+float4(uv,0,0);return v;}","ds_5_0");
 auto ccode=compile("RWStructuredBuffer<float4> values:register(u7);[numthreads(1,1,1)]void main(uint3 id:SV_DispatchThreadID){values[id.x]=operation.Apply();}","cs_5_0");
 ComPtr<ID3D11ClassLinkage> linkage[4];ComPtr<ID3D11ClassInstance> instances[4];for(unsigned i=0;i<4;++i)HR(device->CreateClassLinkage(&linkage[i]));
 ComPtr<ID3D11GeometryShader> geometry;ComPtr<ID3D11HullShader> hull;ComPtr<ID3D11DomainShader> domain;HR(device->CreateGeometryShader(gcode->GetBufferPointer(),gcode->GetBufferSize(),linkage[0].Get(),&geometry));HR(device->CreateHullShader(hcode->GetBufferPointer(),hcode->GetBufferSize(),linkage[1].Get(),&hull));HR(device->CreateDomainShader(dcode->GetBufferPointer(),dcode->GetBufferSize(),linkage[2].Get(),&domain));
 ComPtr<ID3D11ComputeShader> compute;HR(device->CreateComputeShader(ccode->GetBufferPointer(),ccode->GetBufferSize(),linkage[3].Get(),&compute));
 for(unsigned i=0;i<4;++i)HR(linkage[i]->CreateClassInstance("Concrete",0,0,0,0,&instances[i]));
 auto* instance=instances[0].Get();context->GSSetShader(geometry.Get(),&instance,1);instance=instances[1].Get();context->HSSetShader(hull.Get(),&instance,1);instance=instances[2].Get();context->DSSetShader(domain.Get(),&instance,1);instance=instances[3].Get();context->CSSetShader(compute.Get(),&instance,1);
 D3D11_BUFFER_DESC desc{};desc.ByteWidth=64;desc.StructureByteStride=16;desc.MiscFlags=D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;desc.BindFlags=D3D11_BIND_SHADER_RESOURCE|D3D11_BIND_UNORDERED_ACCESS;ComPtr<ID3D11Buffer> resource;HR(device->CreateBuffer(&desc,nullptr,&resource));ComPtr<ID3D11ShaderResourceView> view;HR(device->CreateShaderResourceView(resource.Get(),nullptr,&view));ComPtr<ID3D11UnorderedAccessView> output;HR(device->CreateUnorderedAccessView(resource.Get(),nullptr,&output));auto* rawView=view.Get();ID3D11ShaderResourceView* vertexViews[4]{rawView,rawView,rawView,rawView};context->VSSetShaderResources(6,4,vertexViews);context->HSSetShaderResources(17,1,&rawView);context->DSSetShaderResources(18,1,&rawView);context->GSSetShaderResources(19,1,&rawView);context->PSSetShaderResources(20,1,&rawView);context->CSSetShaderResources(6,1,&rawView);
 D3D11_SHADER_RESOURCE_VIEW_DESC alternateDesc{};alternateDesc.ViewDimension=D3D11_SRV_DIMENSION_BUFFER;alternateDesc.Buffer.FirstElement=1;alternateDesc.Buffer.NumElements=2;
 ComPtr<ID3D11ShaderResourceView> alternate;HR(device->CreateShaderResourceView(resource.Get(),&alternateDesc,&alternate));auto* rawAlternate=alternate.Get();context->HSSetShaderResources(17,1,&rawAlternate);
 const auto pixel=CreateViews(device.Get(),D3D11_BUFFER_UAV_FLAG_APPEND), oldCompute=CreateViews(device.Get(),D3D11_BUFFER_UAV_FLAG_COUNTER);
 const UINT pixelCount=13, computeCount=11;auto* rawPixel=pixel.write.Get();auto* rawCompute=oldCompute.write.Get();
 context->OMSetRenderTargetsAndUnorderedAccessViews(0,nullptr,nullptr,7,1,&rawPixel,&pixelCount);context->CSSetUnorderedAccessViews(7,1,&rawCompute,&computeCount);
 desc={};desc.ByteWidth=32;desc.BindFlags=D3D11_BIND_CONSTANT_BUFFER;ComPtr<ID3D11Buffer> constant;HR(device->CreateBuffer(&desc,nullptr,&constant));auto* rawCB=constant.Get();context->VSSetConstantBuffers(3,1,&rawCB);context->CSSetConstantBuffers(4,1,&rawCB);
 D3D11_SAMPLER_DESC sd{};sd.Filter=D3D11_FILTER_MIN_MAG_MIP_LINEAR;sd.AddressU=sd.AddressV=sd.AddressW=D3D11_TEXTURE_ADDRESS_CLAMP;sd.MaxLOD=D3D11_FLOAT32_MAX;ComPtr<ID3D11SamplerState> sampler;HR(device->CreateSamplerState(&sd,&sampler));auto* rawSampler=sampler.Get();context->PSSetSamplers(2,1,&rawSampler);
 try{
  GPUParticlesCross::DrawBindings optionalStages(context.Get());GPUParticlesRibbon::RenderBindings slots(context.Get());GPUParticlesRibbon::ProducerBindings aliases(context.Get(),std::array<ID3D11Resource*,2>{resource.Get(),pixel.resource.Get()});
  ComPtr<ID3D11ShaderResourceView> actual;context->GSGetShaderResources(19,1,&actual);Check(!actual,"GS resource alias cleared before output");context->DSGetShaderResources(18,1,&actual);Check(!actual,"DS resource alias cleared before output");
  CheckRead(context.Get(),&ID3D11DeviceContext::HSGetShaderResources,17,nullptr,"Ribbon clears a distinct view of the same resource before writing");
  CheckWrite(device.Get(),context.Get(),true,7,nullptr,0);CheckWrite(device.Get(),context.Get(),false,7,nullptr,0);
  ID3D11Buffer* nullCB=nullptr;context->VSSetConstantBuffers(3,1,&nullCB);context->CSSetConstantBuffers(4,1,&nullCB);ID3D11SamplerState* nullSampler=nullptr;context->PSSetSamplers(2,1,&nullSampler);auto* rawOutput=output.Get();context->CSSetUnorderedAccessViews(0,1,&rawOutput,nullptr);context->CSSetShader(nullptr,nullptr,0);
  throw std::runtime_error("injected state failure");
 }catch(const std::runtime_error& error){Check(std::string(error.what())=="injected state failure",error.what());}
 CheckWrite(device.Get(),context.Get(),true,7,rawPixel,pixelCount);
 CheckWrite(device.Get(),context.Get(),false,7,rawCompute,computeCount);
 ComPtr<ID3D11ComputeShader> actualCompute;ComPtr<ID3D11ClassInstance> actualComputeInstance;UINT computeInstances=1;
 context->CSGetShader(&actualCompute,&actualComputeInstance,&computeInstances);Check(actualCompute.Get()==compute.Get()&&computeInstances==1&&actualComputeInstance.Get()==instances[3].Get(),"Ribbon restores actual CS class instance");
 ComPtr<ID3D11Buffer> actualCB;context->CSGetConstantBuffers(4,1,&actualCB);Check(actualCB.Get()==constant.Get(),"CS b4 restored");actualCB.Reset();context->VSGetConstantBuffers(3,1,&actualCB);Check(actualCB.Get()==constant.Get(),"VS b3 restored");ComPtr<ID3D11SamplerState> actualSampler;context->PSGetSamplers(2,1,&actualSampler);Check(actualSampler.Get()==sampler.Get(),"PS s2 restored");
 ComPtr<ID3D11ShaderResourceView> actualView;context->VSGetShaderResources(6,1,&actualView);Check(actualView.Get()==view.Get(),"VS t6 restored");for(UINT slot=7;slot<10;++slot){actualView.Reset();context->VSGetShaderResources(slot,1,&actualView);Check(actualView.Get()==view.Get(),"VS t7..t9 restored");}actualView.Reset();context->HSGetShaderResources(17,1,&actualView);Check(actualView.Get()==alternate.Get(),"distinct HS view of same resource restored");actualView.Reset();context->DSGetShaderResources(18,1,&actualView);Check(actualView.Get()==view.Get(),"DS alias restored");actualView.Reset();context->GSGetShaderResources(19,1,&actualView);Check(actualView.Get()==view.Get(),"GS alias restored");
 ID3D11ClassInstance* actualInstance=nullptr;UINT count=1;ComPtr<ID3D11GeometryShader> actualG;context->GSGetShader(&actualG,&actualInstance,&count);Check(actualG.Get()==geometry.Get()&&count==1&&actualInstance==instances[0].Get(),"GS shader and actual dynamic class restored");if(actualInstance)actualInstance->Release();actualInstance=nullptr;count=1;ComPtr<ID3D11HullShader> actualH;context->HSGetShader(&actualH,&actualInstance,&count);Check(actualH.Get()==hull.Get()&&count==1&&actualInstance==instances[1].Get(),"HS shader and actual dynamic class restored");if(actualInstance)actualInstance->Release();actualInstance=nullptr;count=1;ComPtr<ID3D11DomainShader> actualD;context->DSGetShader(&actualD,&actualInstance,&count);Check(actualD.Get()==domain.Get()&&count==1&&actualInstance==instances[2].Get(),"DS shader and actual dynamic class restored");if(actualInstance)actualInstance->Release();
 context->ClearState();
 CheckUpdateAndL4(device.Get(),context.Get(),compute.Get(),instances[3].Get());
 std::cout<<"UPDATE_AND_L4_BINDINGS=PASS\n";
 CheckNativeSurface(device.Get(),context.Get());
 auto checkDebug=[](ID3D11InfoQueue* messages){
  unsigned errors=0;
  for(UINT64 i=0;i<messages->GetNumStoredMessages();++i){SIZE_T size=0;HR(messages->GetMessage(i,nullptr,&size));std::vector<char> bytes(size);auto* message=reinterpret_cast<D3D11_MESSAGE*>(bytes.data());HR(messages->GetMessage(i,message,&size));if(message->Severity==D3D11_MESSAGE_SEVERITY_ERROR||message->Severity==D3D11_MESSAGE_SEVERITY_CORRUPTION){++errors;std::cerr<<message->pDescription<<'\n';}}
  Check(errors==0,"D3D debug error/corruption");
 };
 checkDebug(info.Get());
 const D3D_FEATURE_LEVEL level=D3D_FEATURE_LEVEL_11_1;
 ComPtr<ID3D11Device> device11_1;ComPtr<ID3D11DeviceContext> context11_1;
 HR(D3D11CreateDevice(nullptr,D3D_DRIVER_TYPE_WARP,nullptr,D3D11_CREATE_DEVICE_DEBUG,&level,1,D3D11_SDK_VERSION,&device11_1,nullptr,&context11_1));
 ComPtr<ID3D11InfoQueue> info11_1;HR(device11_1.As(&info11_1));
 CheckNativeSurface(device11_1.Get(),context11_1.Get());
 checkDebug(info11_1.Get());
 std::cout<<"PASS actual scoped binding assertions="<<checks<<" DEBUG_LAYER=ON errors=0\n";return 0;
}catch(const std::exception& error){std::cout<<"ASSERTION: "<<error.what()<<'\n';return 1;}
