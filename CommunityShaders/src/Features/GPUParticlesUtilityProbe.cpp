#include "GPUParticlesUtilityProbe.h"
#include "GPUParticles.h"
#include "ParticleLightState.h"
#include "VolumetricShadows.h"
#include "Globals.h"
#include "State.h"
#include "Utils/D3D.h"
#include <d3dcompiler.h>
#include <chrono>

namespace ParticleShadowDiagnostics
{
	static void ObserveWriteIdentity(uintptr_t identity, Sample& sample)
	{
		auto* light = reinterpret_cast<RE::BSShadowLight*>(identity);
		if (REL::Module::IsVR()) ObserveLightSample(light, light->GetVRRuntimeData(), sample);
		else ObserveLightSample(light, light->GetRuntimeData(), sample);
	}

	void RecordWriteLight(uint32_t frame, WriteKind kind, uintptr_t identity) noexcept
	{
		if (!writeTrace.Active(frame) || !identity) return;
		try {
			Sample sample;
			ObserveWriteIdentity(identity, sample);
			RecordWriteSample(frame, kind, sample);
		} catch (...) { writeTrace.truncated = true; }
	}

	// All getters below return CPU metadata or AddRef'd interfaces. No copies, maps or GPU resources.
	static void BeforeLocalShadowDraw(ID3D11DeviceContext* context) noexcept
	{
		writeTrace.Draw(globals::state->frameCount, currentWriteLight, [&] {
			WriteEvent event; event.kind = WriteKind::Draw;
			ObserveWriteIdentity(currentWriteLight, event.light);
			winrt::com_ptr<ID3D11DepthStencilView> depth;
			context->OMGetRenderTargets(0, nullptr, depth.put());
			event.depthView = reinterpret_cast<uintptr_t>(depth.get());
			if (depth) {
				D3D11_DEPTH_STENCIL_VIEW_DESC description{}; depth->GetDesc(&description);
				event.depth = DecodeDepthView(description);
				winrt::com_ptr<ID3D11Resource> resource; depth->GetResource(resource.put());
				event.resource = reinterpret_cast<uintptr_t>(resource.get());
				event.texture.resourcePresent = resource.get() != nullptr;
				winrt::com_ptr<ID3D11Texture2D> texture;
				if (resource && SUCCEEDED(resource->QueryInterface(__uuidof(ID3D11Texture2D), texture.put_void()))) {
					D3D11_TEXTURE2D_DESC raw{}; texture->GetDesc(&raw);
					event.texture.texturePresent = true;
					event.texture.width = raw.Width; event.texture.height = raw.Height;
					event.texture.textureSlices = raw.ArraySize; event.texture.textureFormat = raw.Format;
					event.texture.textureMipLevels = raw.MipLevels; event.texture.sampleCount = raw.SampleDesc.Count;
				}
			}
			D3D11_VIEWPORT ports[D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE]{};
			UINT count = static_cast<UINT>(std::size(ports));
			context->RSGetViewports(&count, ports);
			event.viewportCount = count;
			for (size_t index = 0; index < event.viewports.size() && index < count; ++index) {
				const auto& port = ports[index];
				event.viewports[index] = { port.TopLeftX, port.TopLeftY, port.Width, port.Height, port.MinDepth, port.MaxDepth };
			}
			return event;
		});
	}
}

namespace GPUParticlesUtilityProbe
{
namespace
{
// Private data is owned by the shader, so destruction and address reuse cannot
// leave a stale pointer registry. No shader reference is retained.
constexpr GUID contractGuid{0x8e52d539,0x5523,0x4405,{0x8f,0xf2,0xb4,0x42,0xd7,0x50,0x83,0x31}};
constexpr uint32_t contractMagic = 0x1330000;
struct alignas(16) Parameters { float4 anchor; float4x4 transform; uint32_t available[4]{}; };
struct View { bool valid{}; D3D11_SHADER_RESOURCE_VIEW_DESC srv{}; D3D11_TEXTURE2D_DESC texture{}; };
struct Sample { float4 values[12]{}; View main, esram; uint64_t generation{}, mapGeneration{}; uint32_t frame{}, mapFrame{};
	// The world point the sample was taken at, and the anchor revision it was
	// taken at. The point is the CAPTURED one: an anchor that follows its node
	// moves, and the sample has to say where it was measured.
	float sampleWorld[3]{}; uint64_t revision{}; };
winrt::com_ptr<ID3D11ComputeShader> shader;
winrt::com_ptr<ID3D11Buffer> parameters, output, staging;
winrt::com_ptr<ID3D11UnorderedAccessView> outputView;
winrt::com_ptr<ID3D11SamplerState> sampler;
Sample pendingSample, completed;
bool pending{};
// The completed sample's OWNER: the anchor revision it belongs to. The
// payload above is the numbers; this is who they describe, and it is checked
// again every time the readout is drawn.
SampleState sampleState;
uint64_t generation{};
auto lastCapture = std::chrono::steady_clock::time_point{};
thread_local bool busy = false;

bool Variable(ID3D11ShaderReflectionConstantBuffer* buffer, const char* name, UINT offset, UINT size)
{
 D3D11_SHADER_VARIABLE_DESC desc{};
 return SUCCEEDED(buffer->GetVariableByName(name)->GetDesc(&desc)) && desc.StartOffset == offset && desc.Size == size;
}
View Describe(ID3D11ShaderResourceView* view, bool array)
{
 View result{};
 if (!view) return result;
 view->GetDesc(&result.srv);
 winrt::com_ptr<ID3D11Resource> resource;
 view->GetResource(resource.put());
 winrt::com_ptr<ID3D11Texture2D> texture;
 if (FAILED(resource->QueryInterface(__uuidof(ID3D11Texture2D), texture.put_void()))) return result;
 texture->GetDesc(&result.texture);
 result.valid = result.texture.SampleDesc.Count == 1 && (array ?
  result.srv.ViewDimension == D3D11_SRV_DIMENSION_TEXTURE2DARRAY && result.srv.Texture2DArray.ArraySize > 0 :
  result.srv.ViewDimension == D3D11_SRV_DIMENSION_TEXTURE2D && result.srv.Texture2D.MipLevels >= 2);
 return result;
}
void Setup()
{
 if (shader) return;
 auto device = globals::d3d::device;
 winrt::com_ptr<ID3D11ComputeShader> compiled;
 compiled.attach(static_cast<ID3D11ComputeShader*>(Util::CompileShader(L"Data\\Shaders\\GPUParticles\\UtilityShadowProbeCS.hlsl", {}, "cs_5_0")));
 if (!compiled) return;
 D3D11_BUFFER_DESC desc{};
 desc.ByteWidth = sizeof(Parameters); desc.Usage = D3D11_USAGE_DEFAULT; desc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
 DX::ThrowIfFailed(device->CreateBuffer(&desc, nullptr, parameters.put()));
 Util::SetResourceName(parameters.get(), "GPUParticles::UtilityProbeParameters");
 desc.ByteWidth = sizeof(completed.values); desc.BindFlags = D3D11_BIND_UNORDERED_ACCESS;
 desc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED; desc.StructureByteStride = sizeof(float4);
 DX::ThrowIfFailed(device->CreateBuffer(&desc, nullptr, output.put()));
 Util::SetResourceName(output.get(), "GPUParticles::UtilityProbeOutput");
 D3D11_UNORDERED_ACCESS_VIEW_DESC uav{}; uav.ViewDimension = D3D11_UAV_DIMENSION_BUFFER; uav.Buffer.NumElements = 12;
 DX::ThrowIfFailed(device->CreateUnorderedAccessView(output.get(), &uav, outputView.put()));
 Util::SetResourceName(outputView.get(), "GPUParticles::UtilityProbeOutput UAV");
 desc.Usage = D3D11_USAGE_STAGING; desc.BindFlags = 0; desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ; desc.MiscFlags = 0; desc.StructureByteStride = 0;
 DX::ThrowIfFailed(device->CreateBuffer(&desc, nullptr, staging.put()));
 Util::SetResourceName(staging.get(), "GPUParticles::UtilityProbeReadback");
 D3D11_SAMPLER_DESC sd{}; sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
 sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP; sd.MaxLOD = D3D11_FLOAT32_MAX;
 DX::ThrowIfFailed(device->CreateSamplerState(&sd, sampler.put()));
 Util::SetResourceName(sampler.get(), "GPUParticles::UtilityProbeLinearClamp");
 shader = std::move(compiled);
}
// Only CS slots are touched. Preserve class instances as well as the shader.
struct ComputeState
{
 ID3D11DeviceContext* context;
 winrt::com_ptr<ID3D11ComputeShader> previous;
 ID3D11ClassInstance* instances[256]{}; UINT instanceCount = 256;
 ID3D11Buffer* buffers[3]{};
 ID3D11ShaderResourceView* views[3]{};
 ID3D11UnorderedAccessView* uav{};
 ID3D11SamplerState* sample{};
 ComputeState(ID3D11DeviceContext* c) : context(c)
 {
  c->CSGetShader(previous.put(), instances, &instanceCount);
  c->CSGetConstantBuffers(0,1,buffers); c->CSGetConstantBuffers(2,1,buffers+1); c->CSGetConstantBuffers(12,1,buffers+2);
  c->CSGetShaderResources(0,3,views); c->CSGetUnorderedAccessViews(0,1,&uav); c->CSGetSamplers(0,1,&sample);
 }
 ~ComputeState()
 {
  ID3D11ShaderResourceView* empty[3]{}; ID3D11UnorderedAccessView* noUav{};
  context->CSSetShaderResources(0,3,empty); context->CSSetUnorderedAccessViews(0,1,&noUav,nullptr);
  context->CSSetShader(previous.get(),instances,instanceCount);
  context->CSSetConstantBuffers(0,1,buffers); context->CSSetConstantBuffers(2,1,buffers+1); context->CSSetConstantBuffers(12,1,buffers+2);
  context->CSSetShaderResources(0,3,views); context->CSSetUnorderedAccessViews(0,1,&uav,nullptr); context->CSSetSamplers(0,1,&sample);
  for (auto* p : buffers) if(p) p->Release(); for(auto* p : views) if(p) p->Release();
  for(UINT i=0;i<instanceCount;++i) if(instances[i]) instances[i]->Release(); if(uav) uav->Release(); if(sample) sample->Release();
 }
};
}
void RegisterPixelShader(ID3D11PixelShader* target, const void* bytecode, size_t size)
{
 if (!target || !bytecode) return;
 winrt::com_ptr<ID3D11ShaderReflection> reflection;
 if (FAILED(D3DReflect(bytecode,size,__uuidof(ID3D11ShaderReflection),reflection.put_void()))) return;
 D3D11_SHADER_INPUT_BIND_DESC binding{};
 if (FAILED(reflection->GetResourceBindingDescByName("PerGeometry",&binding)) || binding.BindPoint != 2) return;
 auto* geometry = reflection->GetConstantBufferByName("PerGeometry");
 if (!Variable(geometry,"ShadowMapProj",256,144) || !Variable(geometry,"AlphaTestRef",32,16)) return;
 D3D11_SHADER_TYPE_DESC type{};
 if (FAILED(geometry->GetVariableByName("ShadowMapProj")->GetType()->GetDesc(&type)) ||
  type.Class != D3D_SVC_MATRIX_COLUMNS || type.Rows != 4 || type.Columns != 3 || type.Elements != 3) return;
 if (FAILED(reflection->GetResourceBindingDescByName("FrameBuffer::PerFrame",&binding)) || binding.BindPoint != 12 ||
  !Variable(reflection->GetConstantBufferByName("FrameBuffer::PerFrame"),"FrameBuffer::CameraPosAdjust",640,16)) return;
 // A directional Utility contract additionally requires the actual source array.
 if (FAILED(reflection->GetResourceBindingDescByName("TexShadowMapSampler",&binding)) &&
  FAILED(reflection->GetResourceBindingDescByName("TexShadowMapSamplerComp",&binding))) return;
 if ((binding.BindPoint != 3 && binding.BindPoint != 4) || binding.Dimension != D3D_SRV_DIMENSION_TEXTURE2DARRAY) return;
 const uint32_t contract = contractMagic | binding.BindPoint;
 target->SetPrivateData(contractGuid,sizeof(contract),&contract);
}
bool QueryDirectionalShadowmaskContract(ID3D11PixelShader* pixelShader, uint32_t& shadowSrvSlot) noexcept
{
 shadowSrvSlot = 0;
 if (!pixelShader) return false;
 uint32_t magic{};
 UINT bytes = sizeof(magic);
 if (FAILED(pixelShader->GetPrivateData(contractGuid, &bytes, &magic)) || (magic & ~7u) != contractMagic) return false;
 shadowSrvSlot = magic & 7u;
 return true;
}
void BeforeDraw(ID3D11DeviceContext* context)
{
 ParticleShadowDiagnostics::BeforeLocalShadowDraw(context);
 if (context) {
  winrt::com_ptr<ID3D11PixelShader> currentPS;
  context->PSGetShader(currentPS.put(), nullptr, nullptr);
  uint32_t shadowSlot = 0;
  if (QueryDirectionalShadowmaskContract(currentPS.get(), shadowSlot)) {
   winrt::com_ptr<ID3D11ShaderResourceView> mainSRV, sceneDepthSRV;
   winrt::com_ptr<ID3D11Buffer> b0, b2, b12;
   context->PSGetShaderResources(shadowSlot, 1, mainSRV.put());
   context->PSGetShaderResources(2, 1, sceneDepthSRV.put());
   context->PSGetConstantBuffers(0, 1, b0.put());
   context->PSGetConstantBuffers(2, 1, b2.put());
   context->PSGetConstantBuffers(12, 1, b12.put());
   globals::features::gpuParticles.ObserveMeshSunShadowUtilityBeforeDraw(context, shadowSlot,
    mainSRV.get(), sceneDepthSRV.get(), b0.get(), b2.get(), b12.get());
  }
 }
 auto& anchor = globals::features::gpuParticles.shadowAnchorDiagnostics;
 if (!anchor.enabled || !anchor.captured || busy) return;
 struct Guard { Guard(){busy=true;} ~Guard(){busy=false;} } guard;
 try {
  if (pending) {
   D3D11_MAPPED_SUBRESOURCE mapped{};
   const HRESULT hr = context->Map(staging.get(),0,D3D11_MAP_READ,D3D11_MAP_FLAG_DO_NOT_WAIT,&mapped);
   if (hr == S_OK) {
    completed = pendingSample; memcpy(completed.values,mapped.pData,sizeof(completed.values)); context->Unmap(staging.get(),0); pending=false;
    // The sample belongs to the anchor it was captured at. A capture that is
    // still in flight when the anchor is placed again describes the OLD point,
    // and must not be shown as the new point's measurement.
    sampleState.AcceptReadback(pendingSample.revision, anchor.revision, pendingSample.sampleWorld);
   }
   else if (hr != DXGI_ERROR_WAS_STILL_DRAWING) { pending=false; sampleState.haveSample=false; }
   return;
  }
  const auto now = std::chrono::steady_clock::now();
  if (now-lastCapture < std::chrono::seconds(1)) return;
  winrt::com_ptr<ID3D11PixelShader> actual;
  context->PSGetShader(actual.put(),nullptr,nullptr);
  uint32_t magic{}; UINT bytes=sizeof(magic);
  if (!actual || FAILED(actual->GetPrivateData(contractGuid,&bytes,&magic)) || (magic & ~7u) != contractMagic) return;
  lastCapture=now;
  winrt::com_ptr<ID3D11Buffer> geometry, frame;
  context->PSGetConstantBuffers(2,1,geometry.put()); context->PSGetConstantBuffers(12,1,frame.put());
  if (!geometry || !frame) return;
  D3D11_BUFFER_DESC gd{},fd{}; geometry->GetDesc(&gd); frame->GetDesc(&fd);
  if (gd.ByteWidth < 400 || fd.ByteWidth < 656) return;
  auto* scene=globals::game::smState->shadowSceneNode[0];
  auto* sun=scene ? scene->GetRuntimeData().sunShadowDirLight : nullptr;
  if (!sun || sun->GetRuntimeData().shadowmapDescriptors.size() == 0) return;
  Setup(); if(!shader) return;
  winrt::com_ptr<ID3D11ShaderResourceView> main;
  context->PSGetShaderResources(magic & 7u,1,main.put());
  auto* esram=globals::game::renderer->GetDepthStencilData().depthStencils[RE::RENDER_TARGETS_DEPTHSTENCIL::kVOLUMETRIC_LIGHTING_SHADOWMAPS_ESRAM].depthSRV;
  auto& vsm=globals::features::volumetricShadows;
  pendingSample={}; pendingSample.main=Describe(main.get(),true); pendingSample.esram=Describe(esram,true);
  // Where the sample is taken, and which anchor it belongs to.
  pendingSample.sampleWorld[0]=anchor.anchorWorld.x; pendingSample.sampleWorld[1]=anchor.anchorWorld.y; pendingSample.sampleWorld[2]=anchor.anchorWorld.z;
  pendingSample.revision=anchor.revision;
  Parameters p{}; p.anchor=float4(anchor.anchorWorld.x,anchor.anchorWorld.y,anchor.anchorWorld.z,1);
  memcpy(&p.transform,&sun->GetRuntimeData().shadowmapDescriptors[0].lightTransform,sizeof(p.transform));
  p.available[0]=pendingSample.main.valid; p.available[1]=pendingSample.esram.valid; p.available[2]=Describe(vsm.shadowCopySRV,false).valid;
  context->UpdateSubresource(parameters.get(),0,nullptr,&p,0,0);
  ComputeState restore(context);
  ID3D11Buffer* cb=parameters.get(); context->CSSetConstantBuffers(0,1,&cb);
  cb=geometry.get(); context->CSSetConstantBuffers(2,1,&cb); cb=frame.get(); context->CSSetConstantBuffers(12,1,&cb);
  ID3D11ShaderResourceView* inputs[]{p.available[0]?main.get():nullptr,p.available[1]?esram:nullptr,p.available[2]?vsm.shadowCopySRV:nullptr};
  context->CSSetShaderResources(0,3,inputs); auto* s=sampler.get(); context->CSSetSamplers(0,1,&s);
  auto* u=outputView.get(); context->CSSetUnorderedAccessViews(0,1,&u,nullptr); context->CSSetShader(shader.get(),nullptr,0); context->Dispatch(1,1,1);
  u=nullptr; context->CSSetUnorderedAccessViews(0,1,&u,nullptr); context->CopyResource(staging.get(),output.get());
  pendingSample.generation=++generation; pendingSample.frame=globals::state->frameCount;
  pendingSample.mapGeneration=vsm.shadowMapGeneration; pendingSample.mapFrame=vsm.shadowMapFrame; pending=true;
 } catch(const std::exception& e) { logger::warn("[GPU Particles] Utility probe unavailable: {}",e.what()); }
}
void AfterDraw(ID3D11DeviceContext* context) noexcept
{
	if (!context) return;
	globals::features::gpuParticles.ObserveMeshSunShadowUtilityAfterDraw(context);
}

void DrawReadout()
{
 const auto& anchor = globals::features::gpuParticles.shadowAnchorDiagnostics;
 ImGui::TextWrapped("%s",T("feature.gpu_particles.utility_probe_contract","Utility draw probe: reflected actual PS b2/b12; independent descriptor snapshot. Linear clamp, source view-relative slice 0/mip 0; VSM mip 1. Draw and VSM generations are independent."));
 // The anchor's own state. The sample belongs to the anchor, so the readout
 // says whether there IS an anchor for it to belong to.
 ImGui::Text("%s: %s / %s; revision %llu",T("feature.gpu_particles.utility_probe_anchor","Anchor"),
  anchor.enabled ? T("feature.gpu_particles.utility_probe_anchor_enabled","enabled") : T("feature.gpu_particles.utility_probe_anchor_disabled","disabled"),
  anchor.captured ? T("feature.gpu_particles.utility_probe_anchor_captured","captured") : T("feature.gpu_particles.utility_probe_anchor_not_captured","not captured"),
  static_cast<unsigned long long>(anchor.revision));
 // Whether the completed sample may be shown is asked HERE, every time the
 // panel is drawn: the anchor can be replaced long after the sample was
 // completed, and until the question is asked again a finished sample of the
 // OLD anchor would still be on the panel.
 if (!sampleState.CanDisplay(anchor.enabled, anchor.captured, anchor.revision)) {
  if (sampleState.haveSample)
   ImGui::TextUnformatted(T("feature.gpu_particles.utility_probe_stale","Utility draw probe: the completed sample belongs to an earlier anchor; waiting for a new capture"));
  else
   ImGui::TextUnformatted(T("feature.gpu_particles.utility_probe_waiting","Utility draw probe: no completed sample"));
  return;
 }
 ImGui::Text("%s: %llu / %u; VSM %llu / %u",T("feature.gpu_particles.utility_probe_generation","Capture generation/frame"),static_cast<unsigned long long>(completed.generation),completed.frame,static_cast<unsigned long long>(completed.mapGeneration),completed.mapFrame);
 // The point the sample was taken at. It is the CAPTURED point, not the
 // anchor's current one: an anchor that follows its node moves, and the
 // sample has to say where it was measured.
 ImGui::Text("%s: (%.1f, %.1f, %.1f)",T("feature.gpu_particles.utility_probe_sample_world","Sampled world point"),sampleState.sampleWorld[0],sampleState.sampleWorld[1],sampleState.sampleWorld[2]);
 const char* labels[]{T("feature.gpu_particles.utility_probe_official","official LS"),T("feature.gpu_particles.utility_probe_vsm","VSM LS (descriptor at draw)"),T("feature.gpu_particles.utility_probe_delta","delta / bias"),T("feature.gpu_particles.utility_probe_camera","actual CameraPosAdjust"),T("feature.gpu_particles.utility_probe_main","source main depth official/VSM; valid"),T("feature.gpu_particles.utility_probe_esram","source ESRAM depth official/VSM; valid"),T("feature.gpu_particles.utility_probe_moments_official","moments official mean/second/variance/valid"),T("feature.gpu_particles.utility_probe_moments_vsm","moments VSM mean/second/variance/valid")};
 for(int i=0;i<8;++i) { const auto& v=completed.values[i]; ImGui::Text("%s: %.6f %.6f %.6f %.6f",labels[i],v.x,v.y,v.z,v.w); }
 auto view=[](const char* label,const View& v) { ImGui::Text("%s: valid=%u dim=%u first=%u count=%u mip=%u size=%ux%u mips=%u",label,v.valid,v.srv.ViewDimension,v.srv.Texture2DArray.FirstArraySlice,v.srv.Texture2DArray.ArraySize,v.srv.Texture2DArray.MostDetailedMip,v.texture.Width,v.texture.Height,v.texture.MipLevels); };
 view(T("feature.gpu_particles.utility_probe_main_view","Main source view"),completed.main); view(T("feature.gpu_particles.utility_probe_esram_view","ESRAM source view (invalid is unavailable, not zero depth)"),completed.esram);
}
}
