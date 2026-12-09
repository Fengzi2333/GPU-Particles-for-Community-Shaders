#pragma once
#include "LightLimitFix.h"
#include "InverseSquareLighting.h"
#include "GPUParticlesMeshIntegrationPoint.h"
#include <DirectXMath.h>
#include <cmath>

namespace ParticlePointDetail
{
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

	inline float4x4 ComputeInverseViewProj(const float4x4& view, const float4x4& proj) noexcept
	{
		DirectX::XMFLOAT4X4 vm{}, pm{};
		std::memcpy(&vm, &view, sizeof(vm));
		std::memcpy(&pm, &proj, sizeof(pm));
		const DirectX::XMMATRIX mV = DirectX::XMLoadFloat4x4(&vm);
		const DirectX::XMMATRIX mP = DirectX::XMLoadFloat4x4(&pm);
		const DirectX::XMMATRIX mVP = DirectX::XMMatrixMultiply(mP, mV);
		DirectX::XMVECTOR det{};
		DirectX::XMMATRIX inv = DirectX::XMMatrixInverse(&det, mVP);
		const float detVal = DirectX::XMVectorGetX(det);
		if (!std::isfinite(detVal) || std::abs(detVal) <= 1e-30f)
			inv = DirectX::XMMatrixIdentity();
		float4x4 out{};
		DirectX::XMFLOAT4X4 om{};
		DirectX::XMStoreFloat4x4(&om, inv);
		std::memcpy(&out, &om, sizeof(om));
		return out;
	}

	struct alignas(16) Parameters
	{
		float4x4 view, projection;
		float4 camera, depth;
		uint32_t cluster[4]{}, counts[4]{}, particleLights[4]{};
	};
	static_assert(sizeof(Parameters) == 208);
}

inline bool GPUParticles::PrepareFrozenPointInputs(ParticleLighting::Frame& frame, bool wanted, bool publishMesh)
{
	auto& frozen = pointLighting.frozen;
	auto& producer = globals::features::lightLimitFix;
	auto& snapshot = producer.particleSnapshot;

	const bool canReuseFrozen =
		frozen.ready &&
		frozen.frame == frame.frame &&
		globals::state && frame.frame == globals::state->frameCount &&
		producer.loaded &&
		snapshot.publication.Ready(frame.frame, LightLimitFix::MAX_LIGHTS) &&
		frozen.snapshotGeneration == snapshot.generation &&
		frozen.shadowEpoch == snapshot.shadowEpoch &&
		pointLighting.constants && frozen.constants == pointLighting.constants->CB() &&
		linearClampSampler && frozen.sampler == linearClampSampler.get() &&
		producer.lights && frozen.srvs[0] == producer.lights->srv.get() &&
		producer.lightIndexList && frozen.srvs[1] == producer.lightIndexList->srv.get() &&
		producer.lightGrid && frozen.srvs[2] == producer.lightGrid->srv.get() &&
		pointLighting.shadows && frozen.srvs[3] == pointLighting.shadows->srv.get() &&
		pointLighting.rooms && frozen.srvs[4] == pointLighting.rooms->srv.get() &&
		pointLighting.extraLights && frozen.srvs[6] == pointLighting.extraLights->srv.get() &&
		producer.lightTotalCount && frozen.srvs[7] == producer.lightTotalCount->srv.get();

	if (canReuseFrozen) {
		if (!wanted) {
			RevokeMeshPointInputs();
			frame.point = { false, frame.frame, 0, "not_wanted" };
			frame.localShadow = frozen.localShadowVerdict;
			return false;
		}
		const bool particleLightsValid = sceneLightInject.valid &&
			sceneLightInject.lastFrame == frame.frame &&
			sceneLightInject.lastCpuBase == snapshot.clusteredCount &&
			sceneLightInject.owners != nullptr;
		const uint32_t maxGpuClustered = particleLightsValid ?
			std::min(sceneLightInject.lastMaxTotal, producer.maxClusteredLightCount) :
			snapshot.clusteredCount;
		const uint32_t ownerCapacity = particleLightsValid ? LightLimitFix::MAX_LIGHTS : 0u;
		ID3D11ShaderResourceView* ownersSRV = particleLightsValid ? sceneLightInject.owners->srv.get() : nullptr;
		const bool ownersChanged = frozen.maxGpuClustered != maxGpuClustered || frozen.ownerCapacity != ownerCapacity || frozen.srvs[8] != ownersSRV;
		if (ownersChanged) {
			ParticlePointDetail::Parameters parameters{};
			parameters.view = frozen.view; parameters.projection = frozen.projection; parameters.camera = frozen.camera;
			parameters.depth = frozen.depth;
			std::copy_n(frozen.clusterSize, 3, parameters.cluster);
			parameters.cluster[3] = frozen.clusteredCount;
			parameters.counts[0] = snapshot.publication.count; parameters.counts[1] = frozen.roomCount;
			parameters.counts[2] = std::max(bufferCapacity, ribbonConsumer.available ? ribbonConsumer.pointCount : 0u);
			parameters.counts[3] = snapshot.publication.frame;
			parameters.particleLights[0] = maxGpuClustered;
			parameters.particleLights[1] = ownerCapacity;
			parameters.particleLights[2] = 0u;
			parameters.particleLights[3] = frozen.extraCount;
			pointLighting.constants->Update(parameters);
			frozen.maxGpuClustered = maxGpuClustered;
			frozen.ownerCapacity = ownerCapacity;
			frozen.srvs[8] = ownersSRV;
		}
		if (publishMesh && MeshWantsPointLighting()) {
			ID3D11ShaderResourceView* unused = nullptr;
			if (ownersChanged || !TryReuseMeshPointInputs(frame, unused))
				PublishMeshPointInputs(frozen.constants, frozen.srvs, frozen.sampler, frame.frame);
		}
		frame.point = frozen.pointVerdict;
		frame.localShadow = frozen.localShadowVerdict;
		return true;
	}

	frozen = {};
	RevokeMeshPointInputs();
	pointLighting.shadowCount = 0;
	pointLighting.activeShadowMap = nullptr;
	ribbonConsumer.pointReady = false;
	const bool meshRequested = MeshWantsPointLighting();
	const bool baselineInputs = LegacyWantsPointLighting();
	if (pointLighting.meshLedger) pointLighting.meshLedger->Poll();
	if (!ParticleLighting::BeginPointEvaluation(frame,
		wanted,
		producer.loaded, snapshot.publication.Ready(frame.frame, LightLimitFix::MAX_LIGHTS),
		snapshot.lights.size() == snapshot.publication.count && snapshot.identities.size() == snapshot.lights.size() && snapshot.clusteredCount <= snapshot.lights.size(),
		producer.lights && producer.lights->srv && producer.lightTotalCount && producer.lightTotalCount->srv && producer.lightGrid && producer.lightIndexList,
		globals::state && globals::state->sharedDataCB && globals::state->featureDataCB)) return false;
	const bool baselineOwner = baselineInputs;
	const char* failure = "allocation_failed";
	try {
		if (snapshot.rooms.size() > UINT32_MAX / sizeof(LightLimitFix::ParticleRoom)) { frame.point.reason = "invalid_rooms"; return false; }
		const uint32_t extraCount = static_cast<uint32_t>(snapshot.lights.size() - snapshot.clusteredCount);
		const uint32_t extraCapacity = std::max(1u, extraCount);
		const bool growExtras = !pointLighting.extraLights || pointLighting.extraCapacity < extraCapacity;
		const uint32_t roomCount = static_cast<uint32_t>(snapshot.rooms.size());
		const uint32_t roomCapacity = std::max(1u, roomCount);
		const bool growRooms = !pointLighting.rooms || pointLighting.roomCapacity < roomCapacity;
		using GPUParticlesMesh::Integration::PointAllocationPlan;
		PointAllocationPlan plan;
		if (!baselineOwner) {
			if (!pointLighting.constants) plan.Add(1, sizeof(ParticlePointDetail::Parameters));
			if (growExtras) plan.Add(extraCapacity, sizeof(LightLimitFix::LightData));
			if (!pointLighting.shadows) plan.Add(LightLimitFix::MAX_LIGHTS, sizeof(LightLimitFix::ParticleShadow));
			if (growRooms) plan.Add(roomCapacity, sizeof(LightLimitFix::ParticleRoom));
		}
		if (!plan.valid) { frame.point.reason = "mesh_point_representation"; return false; }
		if (plan.candidateBytes && !pointLighting.meshLedger)
			pointLighting.meshLedger = std::make_shared<GPUParticlesMesh::Integration::PointLedger>(globals::d3d::device, globals::d3d::context);
		auto ledger = pointLighting.meshLedger;
		if (ledger) {
			if (!ledger->Current(globals::d3d::device, globals::d3d::context)) throw std::runtime_error("Mesh point device identity mismatch");
			ledger->Reserve(4);
			if (baselineOwner) {
				if (pointLighting.constants) ledger->ReclassifyBaseline(pointLighting.constants->CB());
				if (!growExtras && pointLighting.extraLights) ledger->ReclassifyBaseline(pointLighting.extraLights->resource.get());
				if (pointLighting.shadows) ledger->ReclassifyBaseline(pointLighting.shadows->resource.get());
				if (!growRooms && pointLighting.rooms) ledger->ReclassifyBaseline(pointLighting.rooms->resource.get());
			}
		}
		if (!AdmitMeshPointAllocation(plan.candidateBytes, baselineOwner ? 0ull : (snapshot.lights.size() + 1ull) * sizeof(LightLimitFix::ParticleShadow) + 512ull)) {
			frame.point.reason = "mesh_point_peak_budget";
			return false;
		}
		const auto charge = [&](uint64_t bytes) { return baselineOwner ? 0ull : bytes; };
		const auto replace = [&](std::unique_ptr<Buffer>& target, uint32_t count, uint32_t stride, const char* name) {
			auto candidate = ParticlePointDetail::MakeBuffer(count, stride, false, name);
			if (ledger) ledger->Replace(target ? target->resource.get() : nullptr, candidate->resource.get(), charge(uint64_t(count) * stride));
			target = std::move(candidate);
		};
		if (!pointLighting.constants) {
			auto candidate = std::make_unique<ConstantBuffer>(ConstantBufferDesc<ParticlePointDetail::Parameters>(), "GPUParticles::PointLightingConstants");
			if (ledger) ledger->Replace(nullptr, candidate->CB(), charge(sizeof(ParticlePointDetail::Parameters)));
			pointLighting.constants = std::move(candidate);
		}
		if (growExtras) { replace(pointLighting.extraLights, extraCapacity, sizeof(LightLimitFix::LightData), "GPUParticles::PointExtraLights"); pointLighting.extraCapacity = extraCapacity; }
		if (!pointLighting.shadows) replace(pointLighting.shadows, LightLimitFix::MAX_LIGHTS, sizeof(LightLimitFix::ParticleShadow), "GPUParticles::PointShadows");
		if (growRooms) { replace(pointLighting.rooms, roomCapacity, sizeof(LightLimitFix::ParticleRoom), "GPUParticles::PointRooms"); pointLighting.roomCapacity = roomCapacity; }

		std::vector<LightLimitFix::ParticleShadow> shadows;
		ID3D11ShaderResourceView* shadowMap{};
		bool shadowFailed = false;
		try { producer.GetFrozenParticleShadows(shadows, shadowMap); }
		catch (...) { shadows.assign(snapshot.lights.size(), {}); shadowMap = nullptr; shadowFailed = true; }
		for (auto& shadow : shadows) pointLighting.shadowCount += shadow.parameters.w != 0;
		frame.localShadow = { shadowMap && pointLighting.shadowCount != 0, frame.frame, snapshot.shadowEpoch,
			shadowFailed ? "shadow_capture_failed" : shadowMap && pointLighting.shadowCount != 0 ? "available" : "no_frozen_shadows" };

		failure = "upload_failed";
		if (extraCount > 0) {
			D3D11_MAPPED_SUBRESOURCE mapped{};
			DX::ThrowIfFailed(globals::d3d::context->Map(pointLighting.extraLights->resource.get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped));
			std::memcpy(mapped.pData, snapshot.lights.data() + snapshot.clusteredCount, extraCount * sizeof(LightLimitFix::LightData));
			globals::d3d::context->Unmap(pointLighting.extraLights->resource.get(), 0);
		}
		ParticlePointDetail::Upload(*pointLighting.shadows, shadows);
		ParticlePointDetail::Upload(*pointLighting.rooms, snapshot.rooms);

		const bool particleLightsValid = sceneLightInject.valid &&
			sceneLightInject.lastFrame == frame.frame &&
			sceneLightInject.lastCpuBase == snapshot.clusteredCount &&
			sceneLightInject.owners != nullptr;
		const uint32_t maxGpuClustered = particleLightsValid ?
			std::min(sceneLightInject.lastMaxTotal, producer.maxClusteredLightCount) :
			snapshot.clusteredCount;
		const uint32_t ownerCapacity = particleLightsValid ? LightLimitFix::MAX_LIGHTS : 0u;
		ID3D11ShaderResourceView* ownersSRV = particleLightsValid ? sceneLightInject.owners->srv.get() : nullptr;

		ParticlePointDetail::Parameters parameters{};
		parameters.view = snapshot.view; parameters.projection = snapshot.projection; parameters.camera = snapshot.camera;
		parameters.depth = { snapshot.nearPlane, snapshot.farPlane, snapshot.thirdPerson ? 1.f : 0.f, 0 };
		if (snapshot.clusterCameraValid) std::copy_n(snapshot.clusterSize, 3, parameters.cluster);
		parameters.cluster[3] = snapshot.clusteredCount;
		parameters.counts[0] = snapshot.publication.count; parameters.counts[1] = roomCount;
		parameters.counts[2] = std::max(bufferCapacity, ribbonConsumer.available ? ribbonConsumer.pointCount : 0u);
		parameters.counts[3] = snapshot.publication.frame;
		parameters.particleLights[0] = maxGpuClustered;
		parameters.particleLights[1] = ownerCapacity;
		parameters.particleLights[2] = 0u;
		parameters.particleLights[3] = extraCount;
		pointLighting.constants->Update(parameters);

		if (FAILED(globals::d3d::device->GetDeviceRemovedReason())) throw std::runtime_error("Point upload device removed");

		frozen.frame = frame.frame;
		frozen.snapshotGeneration = snapshot.generation;
		frozen.shadowEpoch = snapshot.shadowEpoch;
		frozen.view = snapshot.view;
		frozen.projection = snapshot.projection;
		frozen.invViewProj = ParticlePointDetail::ComputeInverseViewProj(snapshot.view, snapshot.projection);
		frozen.camera = snapshot.camera;
		frozen.depth = parameters.depth;
		std::copy_n(parameters.cluster, 3, frozen.clusterSize);
		frozen.clusteredCount = snapshot.clusteredCount;
		frozen.extraCount = extraCount;
		frozen.roomCount = roomCount;
		frozen.maxGpuClustered = maxGpuClustered;
		frozen.ownerCapacity = ownerCapacity;
		frozen.thirdPerson = snapshot.thirdPerson;
		frozen.constants = pointLighting.constants->CB();
		frozen.clusterCamera = snapshot.clusterCameraValid ? snapshot.clusterCamera.get() : nullptr;
		frozen.srvs = {
			producer.lights->srv.get(),
			producer.lightIndexList->srv.get(),
			producer.lightGrid->srv.get(),
			pointLighting.shadows->srv.get(),
			pointLighting.rooms->srv.get(),
			shadowMap,
			pointLighting.extraLights->srv.get(),
			producer.lightTotalCount->srv.get(),
			ownersSRV
		};
		frozen.sampler = linearClampSampler.get();

		if (publishMesh && meshRequested)
			PublishMeshPointInputs(frozen.constants, frozen.srvs, frozen.sampler, frame.frame);

		pointLighting.activeShadowMap = shadowMap;
		frame.point = { true, frame.frame, 0, "available" };
		frozen.pointVerdict = frame.point;
		frozen.localShadowVerdict = frame.localShadow;
		frozen.ready = true;
		return true;
	} catch (...) {
		frozen = {};
		RevokeMeshPointInputs();
		pointLighting.activeShadowMap = nullptr;
		frame.point = { false, frame.frame, 0, failure };
		frame.localShadow = { false, frame.frame, snapshot.shadowEpoch, "point_execution_failed" };
		pointLighting.shadowCount = 0;
		return false;
	}
}
