#pragma once
#include "LightLimitFix.h"
#include "InverseSquareLighting.h"
#include "GPUParticlesMeshIntegrationPoint.h"

namespace ParticlePointDetail
{
	/** @brief Local guard for every compute slot used by the point pass, including class instances. */
	struct ComputeState
	{
		ID3D11DeviceContext* context;
		ID3D11ComputeShader* shader{};
		ID3D11ClassInstance* instances[256]{}; UINT instanceCount = 256;
		ID3D11Buffer* constants[4]{};
		ID3D11ShaderResourceView* views[7]{};
		ID3D11UnorderedAccessView* output{};
		ID3D11SamplerState* sampler{};
		ComputeState(ID3D11DeviceContext* c) : context(c)
		{
			c->CSGetShader(&shader, instances, &instanceCount);
			c->CSGetConstantBuffers(0,1,constants); c->CSGetConstantBuffers(5,2,constants+1); c->CSGetConstantBuffers(12,1,constants+3);
			c->CSGetShaderResources(0,7,views); c->CSGetUnorderedAccessViews(0,1,&output); c->CSGetSamplers(0,1,&sampler);
		}
		~ComputeState()
		{
			ID3D11ShaderResourceView* empty[7]{}; ID3D11UnorderedAccessView* noOutput{};
			context->CSSetShaderResources(0,7,empty); context->CSSetUnorderedAccessViews(0,1,&noOutput,nullptr);
			context->CSSetShader(shader,instances,instanceCount);
			context->CSSetConstantBuffers(0,1,constants); context->CSSetConstantBuffers(5,2,constants+1); context->CSSetConstantBuffers(12,1,constants+3);
			context->CSSetUnorderedAccessViews(0,1,&output,nullptr); context->CSSetShaderResources(0,7,views); context->CSSetSamplers(0,1,&sampler);
			if(shader) shader->Release(); if(output) output->Release(); if(sampler) sampler->Release();
			for(auto* p:constants) if(p) p->Release(); for(auto* p:views) if(p) p->Release();
			for(UINT i=0;i<instanceCount;++i) if(instances[i]) instances[i]->Release();
		}
	};

	/** @brief t3 is beyond the shared particle backup. Clear it before writing the result UAV. */
	struct VertexResultSlot
	{
		ID3D11DeviceContext* context;
		ID3D11ShaderResourceView* saved{};
		VertexResultSlot(ID3D11DeviceContext* c) : context(c)
		{
			c->VSGetShaderResources(3,1,&saved);
			ID3D11ShaderResourceView* empty{}; c->VSSetShaderResources(3,1,&empty);
		}
		~VertexResultSlot() { context->VSSetShaderResources(3,1,&saved); if(saved) saved->Release(); }
	};

	inline std::unique_ptr<Buffer> MakeBuffer(uint32_t count, uint32_t stride, bool output, const char* name)
	{
		if (!count || count > (1u << D3D11_REQ_BUFFER_RESOURCE_TEXEL_COUNT_2_TO_EXP) || stride > UINT32_MAX / count) throw std::runtime_error("Invalid point-light buffer size");
		D3D11_BUFFER_DESC d{};
		d.ByteWidth = count * stride; d.StructureByteStride = stride; d.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
		d.BindFlags = D3D11_BIND_SHADER_RESOURCE | (output ? D3D11_BIND_UNORDERED_ACCESS : 0);
		d.Usage = output ? D3D11_USAGE_DEFAULT : D3D11_USAGE_DYNAMIC;
		d.CPUAccessFlags = output ? 0 : D3D11_CPU_ACCESS_WRITE;
		auto buffer = std::make_unique<Buffer>(d,nullptr,name);
		D3D11_SHADER_RESOURCE_VIEW_DESC srv{}; srv.ViewDimension = D3D11_SRV_DIMENSION_BUFFER; srv.Buffer.NumElements = count;
		buffer->CreateSRV(srv);
		if(output) { D3D11_UNORDERED_ACCESS_VIEW_DESC uav{}; uav.ViewDimension = D3D11_UAV_DIMENSION_BUFFER; uav.Buffer.NumElements = count; buffer->CreateUAV(uav); }
		return buffer;
	}

	template<class T> void Upload(Buffer& buffer, const std::vector<T>& values)
	{
		if(values.empty()) return;
		D3D11_MAPPED_SUBRESOURCE mapped{};
		DX::ThrowIfFailed(globals::d3d::context->Map(buffer.resource.get(),0,D3D11_MAP_WRITE_DISCARD,0,&mapped));
		std::memcpy(mapped.pData,values.data(),values.size()*sizeof(T));
		globals::d3d::context->Unmap(buffer.resource.get(),0);
	}

	struct alignas(16) Parameters
	{
		float4x4 view, projection;
		float4 camera, depth;
		uint32_t cluster[4]{}, counts[4]{};
	};
	static_assert(sizeof(Parameters) == 192);
}

inline ID3D11ShaderResourceView* GPUParticles::UpdatePointLighting(ParticleLighting::Frame& frame)
{
	ID3D11ShaderResourceView* prepared = nullptr;
	if (TryReuseMeshPointInputs(frame, prepared)) return prepared;
	RevokeMeshPointInputs();
	pointLighting.shadowCount = 0;
	pointLighting.activeShadowMap = nullptr;
	ribbonConsumer.pointReady = false;
	const bool meshRequested = MeshWantsPointLighting();
	const bool baselineInputs = LegacyWantsPointLighting();
	const uint32_t centerCount = LegacyPointSlotCount();
	if (centerCount == UINT32_MAX) { frame.point = {false,frame.frame,0,"invalid_mesh_point_partition"}; return nullptr; }
	if (pointLighting.meshLedger) pointLighting.meshLedger->Poll();
	auto& producer = globals::features::lightLimitFix;
	auto& snapshot = producer.particleSnapshot;
	if (!ParticleLighting::BeginPointEvaluation(frame,
		std::any_of(emitters.begin(), emitters.end(), [](const auto& emitter) { return emitter.litAmount > 0; }) || meshRequested,
		producer.loaded, snapshot.publication.Ready(frame.frame, LightLimitFix::MAX_LIGHTS),
		(bufferCapacity || ribbonConsumer.available) && snapshot.lights.size() == snapshot.publication.count && snapshot.identities.size() == snapshot.lights.size(),
		(particleBuffer || ribbonConsumer.available) && producer.lightGrid && producer.lightIndexList,
		globals::state && globals::state->sharedDataCB && globals::state->featureDataCB)) return nullptr;
	const bool baselineConsumer = baselineInputs && (centerCount || ribbonConsumer.available);
	if (!baselineConsumer && !meshRequested) { frame.point.reason = "no_surface_consumer"; return nullptr; }
	const char* failure = "shader_failed";
	try {
		const bool inverseSquare = globals::features::inverseSquareLighting.loaded;
		if (pointLighting.inverseSquare != inverseSquare) {
			pointLighting.shader = nullptr;
			pointLighting.compilationAttempted = false;
			pointLighting.inverseSquare = inverseSquare;
		}
		if (baselineConsumer && !pointLighting.shader && !pointLighting.compilationAttempted) {
			pointLighting.compilationAttempted = true;
			std::vector<std::pair<const char*,const char*>> defines;
			if(inverseSquare) defines.push_back({"INVERSE_SQUARE_LIGHTING",nullptr});
			pointLighting.shader.attach(static_cast<ID3D11ComputeShader*>(Util::CompileShader(L"Data\\Shaders\\GPUParticles\\PointLightingCS.hlsl",defines,"cs_5_0")));
		}
		if (baselineConsumer && !pointLighting.shader && !meshRequested) { frame.point.reason = failure; return nullptr; }
		const bool baselineOwner = baselineConsumer && pointLighting.shader;
		failure = "allocation_failed";
		if (snapshot.rooms.size() > UINT32_MAX / sizeof(LightLimitFix::ParticleRoom)) { frame.point.reason = "invalid_rooms"; return nullptr; }
		const uint32_t roomCount = static_cast<uint32_t>(snapshot.rooms.size());
		const uint32_t roomCapacity = std::max(1u,roomCount);
		const bool growRooms = !pointLighting.rooms || pointLighting.roomCapacity < roomCapacity;
		using GPUParticlesMesh::Integration::PointAllocationPlan;
		PointAllocationPlan plan;
		if (!baselineOwner) {
			if (!pointLighting.constants) plan.Add(1,sizeof(ParticlePointDetail::Parameters));
			if (!pointLighting.lights) plan.Add(LightLimitFix::MAX_LIGHTS,sizeof(LightLimitFix::LightData));
			if (!pointLighting.shadows) plan.Add(LightLimitFix::MAX_LIGHTS,sizeof(LightLimitFix::ParticleShadow));
			if (growRooms) plan.Add(roomCapacity,sizeof(LightLimitFix::ParticleRoom));
		}
		if (!plan.valid) { frame.point.reason = "mesh_point_representation"; return nullptr; }
		if (plan.candidateBytes && !pointLighting.meshLedger)
			pointLighting.meshLedger = std::make_shared<GPUParticlesMesh::Integration::PointLedger>(globals::d3d::device,globals::d3d::context);
		auto ledger = pointLighting.meshLedger;
		if (ledger) {
			if (!ledger->Current(globals::d3d::device,globals::d3d::context)) throw std::runtime_error("Mesh point device identity mismatch");
			ledger->Reserve(4); // All candidate entries reserved before any Create/Map/Dispatch.
			if (baselineOwner) {
				if (pointLighting.constants) ledger->ReclassifyBaseline(pointLighting.constants->CB());
				if (pointLighting.lights) ledger->ReclassifyBaseline(pointLighting.lights->resource.get());
				if (pointLighting.shadows) ledger->ReclassifyBaseline(pointLighting.shadows->resource.get());
				if (!growRooms && pointLighting.rooms) ledger->ReclassifyBaseline(pointLighting.rooms->resource.get());
			}
		}
		if (!AdmitMeshPointAllocation(plan.candidateBytes,baselineOwner ? 0ull : (snapshot.lights.size()+1ull)*sizeof(LightLimitFix::ParticleShadow)+512ull)) { frame.point.reason = "mesh_point_peak_budget"; return nullptr; }
		const auto charge = [&](uint64_t bytes) { return baselineOwner ? 0ull : bytes; };
		const auto replace = [&](std::unique_ptr<Buffer>& target,uint32_t count,uint32_t stride,const char* name) {
			auto candidate = ParticlePointDetail::MakeBuffer(count,stride,false,name);
			if (ledger) ledger->Replace(target ? target->resource.get() : nullptr,candidate->resource.get(),charge(uint64_t(count)*stride));
			target = std::move(candidate);
		};
		if (!pointLighting.constants) {
			auto candidate = std::make_unique<ConstantBuffer>(ConstantBufferDesc<ParticlePointDetail::Parameters>(),"GPUParticles::PointLightingConstants");
			if (ledger) ledger->Replace(nullptr,candidate->CB(),charge(sizeof(ParticlePointDetail::Parameters)));
			pointLighting.constants = std::move(candidate);
		}
		if (!pointLighting.lights) replace(pointLighting.lights,LightLimitFix::MAX_LIGHTS,sizeof(LightLimitFix::LightData),"GPUParticles::PointLights");
		if (!pointLighting.shadows) replace(pointLighting.shadows,LightLimitFix::MAX_LIGHTS,sizeof(LightLimitFix::ParticleShadow),"GPUParticles::PointShadows");
		if (growRooms) { replace(pointLighting.rooms,roomCapacity,sizeof(LightLimitFix::ParticleRoom),"GPUParticles::PointRooms"); pointLighting.roomCapacity = roomCapacity; }
		// Legacy occupies a validated prefix. Mesh evaluates per-fragment lamps and never reads center RGB.
		if (centerCount && pointLighting.shader && (pointLighting.capacity != centerCount || !pointLighting.results)) {
			pointLighting.results = ParticlePointDetail::MakeBuffer(centerCount,sizeof(float4),true,"GPUParticles::PointResults");
			pointLighting.capacity = centerCount;
		}
		std::vector<LightLimitFix::ParticleShadow> shadows;
		ID3D11ShaderResourceView* shadowMap{};
		bool shadowFailed = false;
		try { producer.GetFrozenParticleShadows(shadows,shadowMap); }
		catch (...) { shadows.assign(snapshot.lights.size(), {}); shadowMap = nullptr; shadowFailed = true; }
		for(auto& shadow:shadows) pointLighting.shadowCount += shadow.parameters.w != 0;
		frame.localShadow = { shadowMap && pointLighting.shadowCount != 0, frame.frame, snapshot.shadowEpoch,
			shadowFailed ? "shadow_capture_failed" : shadowMap && pointLighting.shadowCount != 0 ? "available" : "no_frozen_shadows" };
		failure = "upload_failed";
		ParticlePointDetail::Upload(*pointLighting.lights,snapshot.lights);
		ParticlePointDetail::Upload(*pointLighting.shadows,shadows);
		ParticlePointDetail::Upload(*pointLighting.rooms,snapshot.rooms);
		ParticlePointDetail::Parameters parameters{};
		parameters.view = snapshot.view; parameters.projection = snapshot.projection; parameters.camera = snapshot.camera;
		parameters.depth = { snapshot.nearPlane,snapshot.farPlane,snapshot.thirdPerson ? 1.f : 0.f,0 };
		if (snapshot.clusterCameraValid) std::copy_n(snapshot.clusterSize,3,parameters.cluster);
		parameters.cluster[3] = snapshot.clusteredCount;
		parameters.counts[0] = snapshot.publication.count; parameters.counts[1] = roomCount;
		parameters.counts[2] = std::max(centerCount, ribbonConsumer.available ? ribbonConsumer.pointCount : 0u); parameters.counts[3] = snapshot.publication.frame;
		pointLighting.constants->Update(parameters);
		auto* context = globals::d3d::context;
		ParticlePointDetail::ComputeState restore(context);
		ID3D11Buffer* constants = pointLighting.constants->CB(); context->CSSetConstantBuffers(0,1,&constants);
		ID3D11Buffer* clusterCamera = snapshot.clusterCameraValid ? snapshot.clusterCamera.get() : nullptr;
		context->CSSetConstantBuffers(12,1,&clusterCamera);
		ID3D11Buffer* shared[] = { globals::state->sharedDataCB->CB(),globals::state->featureDataCB->CB() }; context->CSSetConstantBuffers(5,2,shared);
		ID3D11ShaderResourceView* views[] = { particleBuffer ? particleBuffer->srv.get() : nullptr,pointLighting.lights->srv.get(),producer.lightIndexList->srv.get(),producer.lightGrid->srv.get(),pointLighting.shadows->srv.get(),pointLighting.rooms->srv.get(),shadowMap };
		context->CSSetShaderResources(0,7,views);
		auto* output = centerCount && pointLighting.shader && particleBuffer && pointLighting.results ? pointLighting.results->uav.get() : nullptr; context->CSSetUnorderedAccessViews(0,1,&output,nullptr);
		auto* sampler = linearClampSampler.get(); context->CSSetSamplers(0,1,&sampler);
		context->CSSetShader(pointLighting.shader.get(),nullptr,0);
		globals::profiler->BeginPass("GPUParticles::PointLighting");
		const auto dispatch = ParticleLightState::PointDispatch(centerCount);
		if (output) context->Dispatch(dispatch.x,dispatch.y,1);
		globals::profiler->EndPass();
		// One frozen snapshot and one shadow capture feed both independent outputs.
		// Endpoint failure is caught inside its evaluator and never revokes the main result.
		ID3D11UnorderedAccessView* noOutput=nullptr;context->CSSetUnorderedAccessViews(0,1,&noOutput,nullptr);
		if (baselineInputs) EvaluateRibbonPointLighting(views,constants);
		if (FAILED(globals::d3d::device->GetDeviceRemovedReason())) throw std::runtime_error("Point upload/dispatch device removed");
		if (meshRequested) PublishMeshPointInputs(constants,views,sampler,frame.frame);
		pointLighting.activeShadowMap = shadowMap;
		frame.point = { output != nullptr || ribbonConsumer.pointReady || meshRequested, frame.frame, 0, "available" };
		return output ? pointLighting.results->srv.get() : nullptr;
	} catch (...) {
		RevokeMeshPointInputs();
		pointLighting.activeShadowMap = nullptr;
		frame.point = { false, frame.frame, 0, failure };
		frame.localShadow = { false, frame.frame, snapshot.shadowEpoch, "point_execution_failed" };
		pointLighting.shadowCount = 0;
		return nullptr; // Explicit null binding below selects zero, never a previous frame's results.
	}
}
