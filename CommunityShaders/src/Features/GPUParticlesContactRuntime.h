#pragma once

#include "GPUParticlesNativeInputs.h"

// Included by GPUParticles.cpp after the existing Mesh runtime. All graphics state below
// belongs to the original per-frame update owner; RunGameContact consumes only Work values.

void GPUParticles::InvalidateNativeContact(bool clearRanges) noexcept
{
	if (!nativeContact) return;
	auto& state = *nativeContact;
	if (state.pending) state.pending->cancelled.store(true, std::memory_order_release);
	state.ready.reset();
	state.building.reset();
	state.recycled.reset();
	for (auto& batch : state.pendingPublishSpans) batch.clear();
	state.accumulatedDt = 0.0f;
	++state.revision;
	state.allocationFailed = false;
	if (clearRanges) {
		state.resetRanges |= state.published;
		std::fill(state.particles.begin(), state.particles.end(), GPUParticlesContact::Particle{});
		std::fill(state.dynamicContactInitializedTokens.begin(), state.dynamicContactInitializedTokens.end(), 0ull);
		for (auto& motion : state.dynamicContactMotion) {
			motion = {};
		}
		state.publishedContactFollowIds.clear();
		state.lastPublishedContactFollowIds.clear();
		state.contactPoseDirty = false;
		state.contactPosePublishedLastFrame = false;
	}
}

void GPUParticles::ObserveNativeContactPause(bool paused) noexcept
{
	if (!paused || !nativeContact) return;
	const auto& state = *nativeContact;
	// Inspect the current request, not a pause edge from a retired runtime.
	if (state.ready || state.building || (state.pending && !state.pending->cancelled.load(std::memory_order_relaxed)))
		InvalidateNativeContact(false);
}

void GPUParticles::RetireNativeContact() noexcept
{
	if (!nativeContact) return;
	auto& state = *nativeContact;
	if (!state.pending || state.pending->complete.load(std::memory_order_acquire)) {
		nativeContact.reset();
		return;
	}
	// Keep only the cancelled request as a gate against submitting a second task.
	// The game task owns values, never the upload SRV nor the render-side mirror.
	state.pending->cancelled.store(true, std::memory_order_release);
	state.ready.reset();
	state.building.reset();
	state.recycled.reset();
	for (auto& batch : state.pendingPublishSpans) batch.clear();
	std::vector<uint64_t>().swap(state.dynamicContactInitializedTokens);
	state.accumulatedDt = 0.0f;
	std::vector<GPUParticlesContact::Particle>().swap(state.particles);
	state.rows.reset();
	state.constants.reset();
	state.spansBuffer.reset();
	state.spansCapacity = 0;
	state.chunksBuffer.reset();
	state.chunksCapacity = 0;
	state.publishShaders = {};
	state.device = nullptr;
	state.attempted = state.published = state.resetRanges = false;
}

bool GPUParticles::DispatchNativeContactBatch(uint32_t variant, std::span<const GPUParticlesContact::ContactPublishSpan> spans, bool anyData)
{
	if (spans.empty()) return true;
	if (!nativeContact) return false;
	auto& state = *nativeContact;
	auto* context = globals::d3d::context;
	using namespace GPUParticlesContact;
	if (!context || !particleBuffer || !particleBuffer->uav || !deadCountBuffer || !deadCountBuffer->uav ||
		variant >= state.publishShaders.size() || !state.publishShaders[variant] || !state.constants)
		return false;
	if (anyData && (!state.rows || !state.rows->srv))
		return false;
	if (variant == 1u && (!CrossReady() || !UploadCrossSnapshot(false) || !crossEmitterBuffer || !crossEmitterBuffer->srv ||
		!crossStateBuffer || !crossStateBuffer->uav))
		return false;
	if (variant == 2u && (!meshRuntime || !meshRuntime->committed || !meshRuntime->states ||
		!meshRuntime->states->Ready(meshMainGeneration, updateTiming.frameIndex) ||
		!meshRuntime->states->StateUAV() || !meshRuntime->states->MetaSRV() || !meshRuntime->states->PublicationCB()))
		return false;

	std::vector<GPUParticlesBatch::ActiveSlabChunk> chunks;
	chunks.reserve(spans.size() * 2u);
	for (uint32_t spanIdx = 0; spanIdx < static_cast<uint32_t>(spans.size()); ++spanIdx) {
		const auto& span = spans[spanIdx];
		if (span.quota == 0u || span.freeCount > span.quota ||
			!RangeFits(span.slotBase, span.quota, bufferCapacity) ||
			(span.clear == 0u && !RangeFits(span.contactBase, span.quota, static_cast<uint32_t>(state.particles.size()))))
			return false;
		for (uint32_t off = 0u; off < span.quota; off += GPUParticlesBatch::kSlabChunkSize) {
			chunks.push_back(GPUParticlesBatch::ActiveSlabChunk{ span.slotBase + off, spanIdx });
		}
	}
	if (chunks.empty()) return true;
	if (chunks.size() > D3D11_CS_DISPATCH_MAX_THREAD_GROUPS_PER_DIMENSION)
		return false;

	struct alignas(16) BatchPublishCBData
	{
		uint32_t chunkCount = 0;
		uint32_t padding[3] = { 0u, 0u, 0u };
	};
	static_assert(sizeof(BatchPublishCBData) == 16);

	try {
		if (!GPUParticlesBatch::EnsureDynamicStructuredBuffer<ContactPublishSpan>(
				state.spansBuffer, state.spansCapacity, static_cast<uint32_t>(spans.size()), "GPUParticles::ContactSpans"))
			return false;
		GPUParticlesBatch::UploadDynamicStructuredBuffer<ContactPublishSpan>(
			*state.spansBuffer, spans, GPUParticlesBatch::DynamicTailPolicy::LeaveUninitialized);

		if (!GPUParticlesBatch::EnsureDynamicStructuredBuffer<GPUParticlesBatch::ActiveSlabChunk>(
				state.chunksBuffer, state.chunksCapacity, static_cast<uint32_t>(chunks.size()), "GPUParticles::ContactChunks"))
			return false;
		GPUParticlesBatch::UploadDynamicStructuredBuffer<GPUParticlesBatch::ActiveSlabChunk>(
			*state.chunksBuffer, std::span<const GPUParticlesBatch::ActiveSlabChunk>(chunks),
			GPUParticlesBatch::DynamicTailPolicy::LeaveUninitialized);

		state.constants->Update(BatchPublishCBData{ static_cast<uint32_t>(chunks.size()) });
	} catch (...) {
		return false;
	}

	ID3D11Buffer* cb01[2] = { state.constants->CB(), perFrameCB->CB() };
	ID3D11ShaderResourceView* srvs[4] = {
		anyData ? state.rows->srv.get() : nullptr,
		state.spansBuffer->srv.get(),
		variant == 1u ? crossEmitterBuffer->srv.get() : (variant == 2u ? meshRuntime->states->MetaSRV() : nullptr),
		state.chunksBuffer->srv.get()
	};
	ID3D11UnorderedAccessView* mainUav = particleBuffer->uav.get();
	ID3D11UnorderedAccessView* countUav = deadCountBuffer->uav.get();
	ID3D11UnorderedAccessView* auxUav = variant == 1u ? crossStateBuffer->uav.get()
		: (variant == 2u ? meshRuntime->states->StateUAV() : nullptr);

	context->CSSetShader(state.publishShaders[variant].get(), nullptr, 0);
	context->CSSetConstantBuffers(0, 2, cb01);
	if (variant == 2u) {
		ID3D11Buffer* pubCb = meshRuntime->states->PublicationCB();
		context->CSSetConstantBuffers(3, 1, &pubCb);
	}
	context->CSSetShaderResources(0, 4, srvs);
	context->CSSetUnorderedAccessViews(0, 1, &mainUav, nullptr);
	context->CSSetUnorderedAccessViews(2, 1, &countUav, nullptr);
	if (auxUav)
		context->CSSetUnorderedAccessViews(3, 1, &auxUav, nullptr);

	context->Dispatch(static_cast<UINT>(chunks.size()), 1u, 1u);

	ID3D11UnorderedAccessView* emptyUav = nullptr;
	ID3D11ShaderResourceView* emptySrvs[4] = { nullptr, nullptr, nullptr, nullptr };
	ID3D11Buffer* emptyCbs[2] = { nullptr, nullptr };
	context->CSSetUnorderedAccessViews(0, 1, &emptyUav, nullptr);
	context->CSSetUnorderedAccessViews(2, 1, &emptyUav, nullptr);
	if (auxUav)
		context->CSSetUnorderedAccessViews(3, 1, &emptyUav, nullptr);
	if (variant == 2u) {
		ID3D11Buffer* emptyCb3 = nullptr;
		context->CSSetConstantBuffers(3, 1, &emptyCb3);
	}
	context->CSSetShaderResources(0, 4, emptySrvs);
	context->CSSetConstantBuffers(0, 2, emptyCbs);
	return true;
}

namespace GPUParticlesContact
{
	inline void LogSample(const Work& work, uint32_t frame, uint32_t publishedSlots, const char* stage)
	{
		const auto& counts = work.counts;
		logger::info("[GPUParticles Contact] stage={} frame={} age_frames={} slots={} published_slots={} segments={} rays={} precheck_reject={} bounce={} kill={} miss={} unknown={} budget=0 game_ms={:.3f}",
			stage, work.ticket.frame, frame - work.ticket.frame, work.rows.size(), publishedSlots, counts.segments, counts.rays,
			counts.segments - counts.rays, counts.bounce, counts.kill, counts.miss, counts.unknown, counts.cpuMilliseconds);
	}
}

bool GPUParticles::PrepareNativeContactFrame(float dt, bool paused)
{
	using namespace GPUParticlesContact;
	const uint32_t totalContactSlots = TotalContactSlots();
	if (totalContactSlots == 0) {
		RetireNativeContact();
		return true;
	}
	try { if (!nativeContact) nativeContact = std::make_unique<NativeContactRuntime>(); }
	catch (...) { return true; } // no publication to revoke
	auto& state = *nativeContact;
	const auto scene = CurrentScene();
	const auto pool = frameLifecycle.Generation();
	const auto frame = globals::state->frameCount;
	auto* device = globals::d3d::device;
	bool needCross = false, needMesh = false;
	for (const auto& emitter : emitters) {
		if (!emitter.contact.IsNativePick()) continue;
		if (emitter.contactBase == UINT32_MAX && tier1ContactSlots == 0u) continue;
		needCross |= emitter.renderMode == RenderMode::CrossBillboard;
		needMesh |= emitter.renderMode == RenderMode::Mesh;
	}
	const bool capacityMismatch = state.attempted &&
		(state.particles.size() != totalContactSlots ||
		 (state.rows && state.rows->desc.ByteWidth != uint64_t(totalContactSlots) * sizeof(Row)));
	const bool variantMismatch = state.attempted &&
		(!state.publishShaders[0] || (needCross && !state.publishShaders[1]) || (needMesh && !state.publishShaders[2]));
	if (state.device.get() != device || capacityMismatch || variantMismatch) {
		InvalidateNativeContact(true);
		state.rows.reset(); state.constants.reset(); state.publishShaders = {};
		state.spansBuffer.reset(); state.spansCapacity = 0;
		state.chunksBuffer.reset(); state.chunksCapacity = 0;
		state.device.copy_from(device);
		state.attempted = false;
	}
	if (state.scene != scene || state.pool != pool) {
		InvalidateNativeContact(true);
		state.scene = scene;
		state.pool = pool;
	}
	for (auto& batch : state.pendingPublishSpans) batch.clear();
	state.ready.reset();
	state.building.reset();
	state.publishedSlots = 0;
	const Ticket now{ scene, pool, state.revision, frame };
	if (paused) {
		state.accumulatedDt = 0.0f;
	} else if (dt > 0.0f && std::isfinite(dt)) {
		state.accumulatedDt = std::min(state.accumulatedDt + dt, 0.1f);
	}
	if (state.pending && state.pending->complete.load(std::memory_order_acquire)) {
		auto finished = std::move(state.pending);
		if (finished->Matches(totalContactSlots, nativeContactEmitters)) {
			// dt belongs to the next request. A zero-step frame can still publish prior work.
			if (!paused && finished->usable && !finished->cancelled.load(std::memory_order_relaxed) && finished->ticket.CanConsume(now)) {
				state.ready = std::move(finished);
			} else {
				if (!paused && scene && finished->ticket.scene == scene && finished->ticket.pool == pool &&
					finished->ticket.revision == state.revision && state.ShouldSample(frame, false)) LogSample(*finished, frame, 0, "discarded");
				state.recycled = std::move(finished);
			}
		}
	} else if (state.pending && paused) {
		// Ordinary frame delay and lack of a new step are not revocation.
		state.pending->cancelled.store(true, std::memory_order_release);
	}
	if (!state.attempted && device) {
		state.attempted = true;
		state.rows.reset();
		state.constants.reset();
		state.spansBuffer.reset(); state.spansCapacity = 0;
		state.chunksBuffer.reset(); state.chunksCapacity = 0;
		state.publishShaders = {};
		try {
			if (nativeContactSlots > bufferCapacity) throw std::runtime_error("contact range exceeds current particle pool");
			state.particles.assign(totalContactSlots, Particle{});
			state.dynamicContactInitializedTokens.assign(kMaxDynamicInstances, 0ull);
			constexpr auto path = L"Data\\Shaders\\GPUParticles\\NativeContactPublishCS.hlsl";
			state.publishShaders[0].attach(static_cast<ID3D11ComputeShader*>(Util::CompileShader(path, {}, "cs_5_0")));
			bool cross = false, mesh = false;
			for (const auto& emitter : emitters) {
				if (!emitter.contact.IsNativePick()) continue;
				if (emitter.contactBase == UINT32_MAX && tier1ContactSlots == 0u) continue;
				cross |= emitter.renderMode == RenderMode::CrossBillboard;
				mesh |= emitter.renderMode == RenderMode::Mesh;
			}
			if (cross) state.publishShaders[1].attach(static_cast<ID3D11ComputeShader*>(Util::CompileShader(path, { { "GPUPARTICLES_CROSS_BILLBOARD", "1" } }, "cs_5_0")));
			if (mesh) state.publishShaders[2].attach(static_cast<ID3D11ComputeShader*>(Util::CompileShader(path, { { "GPUPARTICLES_MESH", "1" } }, "cs_5_0")));
			if (!state.publishShaders[0] || (cross && !state.publishShaders[1]) || (mesh && !state.publishShaders[2]))
				throw std::runtime_error("publication shader missing");
			state.constants = std::make_unique<ConstantBuffer>(ConstantBufferDesc(16), "GPUParticles::ContactPublishBatchCB");
			const auto desc = StructuredBufferDesc<Row>(uint64_t(totalContactSlots), false, true);
			state.rows = std::make_unique<Buffer>(desc, nullptr, "GPUParticles::ContactRows");
			D3D11_SHADER_RESOURCE_VIEW_DESC view{};
			view.Format = DXGI_FORMAT_UNKNOWN;
			view.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
			view.Buffer.NumElements = totalContactSlots;
			state.rows->CreateSRV(view);
			logger::info("[GPUParticles Contact] mode=NativePickFullQuery static_slots={} tier1_slots={} emitters={} ABI=96B slot_limit=shared_pool query_budget_us=0 stage=ready",
				nativeContactSlots, tier1ContactSlots, nativeContactEmitters);
		} catch (...) {
			state.rows.reset();
			logger::warn("[GPUParticles Contact] publication unavailable for {} slots; opt-in emitters fallback skipped", totalContactSlots);
		}
	}
	if (state.resetRanges) {
		std::vector<ContactPublishSpan> clearSpans;
		for (uint32_t index = 0; index < emitters.size(); ++index) {
			auto& definition = emitters[index];
			if (definition.contactBase == UINT32_MAX || definition.quota == 0u) continue;
			ContactPublishSpan span{};
			span.contactBase = definition.contactBase;
			span.slotBase = definition.slotBase;
			span.quota = definition.quota;
			span.deadCountIndex = index;
			span.emitterIndex = index;
			span.freeCount = definition.quota;
			span.dt = 0.0f;
			span.clear = 1u;
			clearSpans.push_back(span);
			definition.emitterInitialized = false;
		}
		if (!clearSpans.empty() && !DispatchNativeContactBatch(0u, clearSpans, false)) {
			particlePoolRebuildPending = true;
			return false;
		}
		state.published = false;
		state.resetRanges = false;
	}
	if (state.ready) {
		D3D11_MAPPED_SUBRESOURCE mapped{};
		auto* context = globals::d3d::context;
		if (state.rows && SUCCEEDED(context->Map(state.rows->resource.get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped))) {
			std::memcpy(mapped.pData, state.ready->rows.data(), state.ready->rows.size() * sizeof(Row));
			context->Unmap(state.rows->resource.get(), 0);
		} else {
			if (state.ShouldSample(frame, false)) LogSample(*state.ready, frame, 0, "upload_failed");
			state.recycled = std::move(state.ready);
		}
	}
	if (!scene || !state.rows || state.pending || paused || state.accumulatedDt <= 0.0f) return true;
	try {
		if (state.recycled && state.recycled->Matches(totalContactSlots, nativeContactEmitters)) {
			state.building = std::move(state.recycled);
		} else if (!state.allocationFailed) {
			state.building = std::make_shared<Work>(totalContactSlots, nativeContactEmitters);
		}
		if (state.building) state.building->Begin(now, state.accumulatedDt, static_cast<float>(simTimeSeconds));
	} catch (...) {
		state.allocationFailed = true;
		logger::warn("[GPUParticles Contact] cannot allocate CPU batch for {} slots; pending output remains governed by the current ticket", totalContactSlots);
	}
	return true;
}

void GPUParticles::AdvanceNativeContactEmitter(EmitterDefinition& definition, uint32_t emitterIndex, uint32_t variant, float,
	GPUParticlesNativeInputs::Velocity inheritedVelocity, GPUParticlesNativeInputs::SourceTicket nativeSource)
{
	using namespace GPUParticlesContact;
	definition.lastSpawnCount = 0;
	if (!nativeContact || !nativeContact->rows || variant >= nativeContact->publishShaders.size() || !nativeContact->publishShaders[variant]) return;
	auto& state = *nativeContact;
	const uint32_t begin = definition.contactBase, quota = definition.quota;
	if (!quota || !RangeFits(begin, quota, nativeContactSlots)) return;
	if (definition.shape.type == ShapeType::PointCloud && definition.shape.contactPoints.empty()) return;
	const auto origin = ResolveWorldOrigin(definition);
	const bool hadPrevPos = definition.emitterInitialized;
	if (!definition.emitterInitialized) {
		definition.previousWorldPosition = origin;
		definition.emitterInitialized = true;
	}
	const auto commitSchedule = [&](const Work::Schedule& schedule) {
		definition.emissionAccumulator = schedule.accumulator;
		definition.burstTimer = schedule.timer;
		definition.burstsFired = schedule.fired;
		definition.pendingManualBursts -= std::min(definition.pendingManualBursts, schedule.manual);
		definition.nativeContactBursts.Published(schedule.nativeSource, schedule.nativeBursts);
		definition.previousWorldPosition = float3(schedule.origin.x, schedule.origin.y, schedule.origin.z);
		definition.smoothedNodeVelocity = float3(schedule.smoothedNodeVelocity.x, schedule.smoothedNodeVelocity.y, schedule.smoothedNodeVelocity.z);
		definition.lastNodeIdentity = schedule.nodeIdentity;
	};

	const Work::Input* readyEntry = nullptr;
	if (state.ready) {
		for (const auto& entry : state.ready->inputs) {
			if (entry.active && entry.instanceToken == 0ull && entry.emitterIndex == emitterIndex &&
				entry.begin == begin && entry.quota == quota) {
				readyEntry = &entry;
				break;
			}
		}
		if (readyEntry) {
			const auto& submitted = readyEntry->schedule.nativeSource;
			if (submitted && (submitted != nativeSource || !GPUParticlesNativeInputs::Inputs::Get().IsCurrent(submitted)))
				readyEntry = nullptr;
		}
	}
	if (readyEntry) {
		if (state.scene.epoch != sceneEpoch.load(std::memory_order_acquire)) {
			InvalidateNativeContact(true);
			throw std::runtime_error("native collision scene revoked during publication");
		}
		uint32_t births = 0;
		for (uint32_t i = begin; i < begin + quota; ++i) {
			const auto& row = state.ready->rows[i];
			state.particles[i] = row.particle;
			births += row.birth;
		}
		ContactPublishSpan span{};
		span.contactBase = begin;
		span.slotBase = definition.slotBase;
		span.quota = quota;
		span.deadCountIndex = emitterIndex;
		span.emitterIndex = emitterIndex;
		span.freeCount = readyEntry->outFreeCount;
		span.dt = state.ready->dt;
		span.clear = 0u;
		span.birthOrientation = readyEntry->schedule.birthOrientation;
		state.pendingPublishSpans[variant].push_back(span);
		commitSchedule(readyEntry->schedule);
		state.published = true;
		state.publishedSlots += quota;
		definition.lastSpawnCount = births;
		if (readyEntry->schedule.hostFollowWeight > 0.0f) {
			const uint32_t simTableCapacity = static_cast<uint32_t>(emitters.size()) + kMaxDynamicInstances;
			if (instancePoseScratch.size() < simTableCapacity) {
				GPUParticlesBatch::InstancePoseEntry defaultPose{};
				defaultPose.curRot[3] = 1.0f;
				defaultPose.prevRot[3] = 1.0f;
				instancePoseScratch.resize(simTableCapacity, defaultPose);
			}
			auto& pose = instancePoseScratch[emitterIndex];
			pose.curPos[0] = readyEntry->schedule.origin.x;
			pose.curPos[1] = readyEntry->schedule.origin.y;
			pose.curPos[2] = readyEntry->schedule.origin.z;
			pose.curPos[3] = -1.0f;
			pose.curRot[0] = readyEntry->schedule.hostFollowVelWS.x;
			pose.curRot[1] = readyEntry->schedule.hostFollowVelWS.y;
			pose.curRot[2] = readyEntry->schedule.hostFollowVelWS.z;
			pose.curRot[3] = readyEntry->schedule.hostFollowWeight;
			pose.prevPos[0] = readyEntry->schedule.origin.x;
			pose.prevPos[1] = readyEntry->schedule.origin.y;
			pose.prevPos[2] = readyEntry->schedule.origin.z;
			pose.prevPos[3] = 1.0f;
			pose.prevRot[0] = readyEntry->schedule.hostFollowFalloff;
			pose.prevRot[1] = state.ready->dt;
			pose.prevRot[2] = 0.0f;
			pose.prevRot[3] = 0.0f;
			state.publishedContactFollowIds.push_back(emitterIndex);
			state.contactPoseDirty = true;
		}
	}

	if (!state.building) return;
	const float stepDt = state.building->dt;
	const void* curNodeId = static_cast<const void*>(definition.attachNode.get());
	const HostMotionResult motion = EvaluateHostMotion(
		origin, definition.previousWorldPosition, hadPrevPos, stepDt,
		curNodeId, definition.lastNodeIdentity, definition.smoothedNodeVelocity);
	const float travel = motion.travelDistance;
	if (!std::isfinite(travel) || !std::isfinite(definition.emissionAccumulator +
		std::max(definition.spawnRate, 0.0f) * stepDt + std::max(definition.spawnRateDistance, 0.0f) * travel)) return;
	const float emissionArea = definition.spawnRateArea > 0.0f ? ResolveEmissionSurfaceArea(definition, emitterIndex) : 0.0f;
	const uint32_t manual = definition.pendingManualBursts;
	const uint32_t nativeBursts = GPUParticlesNativeInputs::Inputs::Get().IsCurrent(nativeSource) ?
		definition.nativeContactBursts.Count() : 0;
	const uint64_t manualThisBatch = std::min<uint64_t>(uint64_t(manual) + nativeBursts, UINT32_MAX);
	const uint64_t manualParticles = manualThisBatch * static_cast<uint64_t>(definition.burstCount);
	GPUParticlesKernel::EmissionClockState clock{
		definition.emissionAccumulator,
		definition.burstTimer,
		definition.burstsFired
	};
	const auto sched = AdvanceEmissionSchedule(
		definition, clock, stepDt, travel, emissionArea, 1.0f, quota, manualParticles);

	Work::Input input{};
	input.instanceToken = 0ull;
	input.emitterIndex = emitterIndex;
	input.deadCountIndex = emitterIndex;
	input.slotBase = definition.slotBase;
	input.begin = begin;
	input.quota = quota;
	input.variant = variant;
	input.config = definition.contact;
	auto& schedule = input.schedule;
	schedule.accumulator = clock.accumulator;
	schedule.timer = clock.burstTimer;
	schedule.fired = clock.burstsFired;
	schedule.manual = manual;
	schedule.origin = ToContact(origin);
	const auto saved = variant == 1u ? crossSnapshot[emitterIndex].baseOrientation :
		variant >= 2u ? meshRuntime->frameMetadata[emitterIndex].frameOrientation : GPUParticlesCross::Quaternion{};
	schedule.birthOrientation = { saved.x, saved.y, saved.z, saved.w };
	const uint32_t requested = sched.totalSpawnCount;
	const float3 nextSmoothed = motion.nextSmoothedNodeVelocity;
	schedule.smoothedNodeVelocity = ToContact(nextSmoothed);
	schedule.nodeIdentity = curNodeId;

	const bool useNodeDelta = definition.sourceVelocityScale != 0.0f &&
		(definition.velocitySource == EmitterDefinition::VelocitySourceMode::NodeDelta ||
		(definition.velocitySource == EmitterDefinition::VelocitySourceMode::Auto && definition.attachNode != nullptr));
	const GPUParticlesContact::Vec3 resolvedInheritedVel = useNodeDelta ?
		GPUParticlesContact::Vec3{
			nextSmoothed.x * definition.sourceVelocityScale,
			nextSmoothed.y * definition.sourceVelocityScale,
			nextSmoothed.z * definition.sourceVelocityScale } :
		GPUParticlesContact::Vec3{ inheritedVelocity.x, inheritedVelocity.y, inheritedVelocity.z };

	schedule.nativeBursts = nativeBursts;
	if (nativeBursts || (!useNodeDelta && requested && inheritedVelocity != GPUParticlesNativeInputs::Velocity{}))
		schedule.nativeSource = nativeSource;
	const auto emitter = BuildEmitterData(definition, origin, emitterIndex, definition.slotBase, requested);
	bool hasShapeQuat = false;
	const bool needHostRot = definition.attachRotateDirection ||
		(definition.shape.inheritHostRotation == ShapeDefinition::HostRotationMode::On);
	const RE::NiMatrix3* rotPtr = (definition.attachNode && needHostRot) ? &definition.attachNode->world.rotate : nullptr;
	const float4 shapeQuat = ResolveShapeOrientationQuat(definition.shape, definition.attachRotateDirection, rotPtr, hasShapeQuat);
	const BirthInput birth{ .previousOrigin = ToContact(motion.effectivePrevPos), .origin = ToContact(emitter.position),
		.direction = ToContact(emitter.direction), .halfExtents = ToContact(emitter.halfExtents),
		.shape = static_cast<Shape>(emitter.shapeType), .shapeMode = emitter.shapeMode,
		.radius = emitter.radius, .height = emitter.shapeHeight, .scale = ToContact(emitter.shapeScale), .jitter = emitter.shapeJitter, .surfaceBias = emitter.surfaceBias,
		.spread = emitter.spread, .speedMin = emitter.speedMinMax.x, .speedMax = emitter.speedMinMax.y,
		.lifeMin = emitter.lifeMin, .lifeMax = emitter.lifeMax, .points = definition.shape.contactPoints,
		.inheritedVelocity = resolvedInheritedVel,
		.sizeJitter = definition.sizeJitter, .sizeJitterRange = definition.sizeJitterRange,
		.shapeOrientation = { shapeQuat.x, shapeQuat.y, shapeQuat.z, shapeQuat.w },
		.velocityMode = static_cast<uint32_t>(definition.velocityMode),
		.hostFollowWeight = 0.0f };
	float3 safeFollowDelta{};
	float effectiveFollowWeight = 0.0f;
	if (definition.hostFollowWeight > 0.0f && stepDt > 1e-4f && hadPrevPos && !motion.discontinuous) {
		const float3 rawDelta = origin - motion.effectivePrevPos;
		const float lenSq = rawDelta.LengthSquared();
		if (std::isfinite(lenSq) && lenSq <= definition.hostFollowMaxStep * definition.hostFollowMaxStep) {
			safeFollowDelta = rawDelta;
			effectiveFollowWeight = definition.hostFollowWeight;
		}
	}
	const_cast<BirthInput&>(birth).hostFollowWeight = effectiveFollowWeight;
	schedule.hostFollowVelWS = (stepDt > 1e-4f && effectiveFollowWeight > 0.0f) ?
		Vec3{ safeFollowDelta.x / stepDt, safeFollowDelta.y / stepDt, safeFollowDelta.z / stepDt } :
		Vec3{};
	schedule.hostFollowWeight = effectiveFollowWeight;
	schedule.hostFollowFalloff = definition.hostFollowFalloff;
	input.forces = {
		ToContact(emitter.gravity),
		definition.drag,
		definition.axialAccel,
		definition.turbulenceStrength,
		definition.turbulenceFreq,
		ToContact(frameWorldWind),
		definition.windScale,
		definition.effectiveAirDrag,
		ToContact(safeFollowDelta),
		effectiveFollowWeight,
		definition.hostFollowFalloff
	};
	uint32_t birthIndex = 0;
	for (uint32_t i = 0; i < quota; ++i) {
		const uint32_t n = begin + i;
		auto& row = state.building->rows[n];
		row = { .particle = state.particles[n] };
		if (row.particle.maxLife <= 0.0f && birthIndex < requested)
			row = Birth(birth, emitterIndex, definition.slotBase + i, updateTiming.frameIndex, birthIndex++, requested, stepDt, sched.pointBurstCount, sched.burstTime);
		input.active |= row.particle.maxLife > 0;
	}
	if (input.active)
		state.building->inputs.push_back(std::move(input));
	else
		commitSchedule(schedule);
}

void GPUParticles::AdvanceDynamicContactInstances(float, const GPUParticlesNativeInputs::Inputs::Update* a_native)
{
	using namespace GPUParticlesContact;
	if (tier1ContactSlots == 0u || !nativeContact || !nativeContact->rows || !nativeContact->publishShaders[0])
		return;
	auto& state = *nativeContact;
	const uint32_t totalContactSlots = TotalContactSlots();
	const uint32_t dynamicContactBase = nativeContactSlots;
	const uint32_t staticCount = static_cast<uint32_t>(emitters.size());
	auto& mutableInstances = runtimeKernel.MutableInstances();

	const auto resolvePreset = [&](const std::string& presetName, const EmitterDefinition*& outDef, uint32_t& outIdx) -> bool {
		for (uint32_t ei = 0; ei < staticCount; ++ei) {
			if (emitters[ei].name == presetName) {
				outDef = &emitters[ei];
				outIdx = ei;
				return true;
			}
		}
		return false;
	};

	const auto variantReady = [&](const EmitterDefinition& def, uint32_t presetIndex, uint32_t& outVariant) -> bool {
		if (def.renderMode == RenderMode::Mesh) {
			outVariant = 2u;
			return outVariant < state.publishShaders.size() && state.publishShaders[2] &&
				MeshReady(presetIndex) && meshRuntime && meshRuntime->committed && meshRuntime->states &&
				meshRuntime->states->Ready(meshMainGeneration, updateTiming.frameIndex);
		}
		if (def.renderMode == RenderMode::CrossBillboard) {
			outVariant = 1u;
			return outVariant < state.publishShaders.size() && state.publishShaders[1] && CrossReady();
		}
		outVariant = 0u;
		return true;
	};

	if (state.ready) {
		if (state.scene.epoch != sceneEpoch.load(std::memory_order_acquire)) {
			InvalidateNativeContact(true);
			throw std::runtime_error("native collision scene revoked during dynamic publication");
		}
		for (const auto& entry : state.ready->inputs) {
			if (!entry.active || entry.instanceToken == 0ull)
				continue;
			const uint32_t slot = GPUParticlesKernel::TokenSlot(entry.instanceToken);
			if (slot >= mutableInstances.size())
				continue;
			auto& rec = mutableInstances[slot];
			// Dual identity + SimBackend fencing: preempted DrainOnly or reaped instances reject stale receipts.
			if (rec.token != entry.instanceToken ||
				rec.simBackend != GPUParticlesKernel::SimBackend::CpuNativePick ||
				(rec.state != GPUParticlesKernel::InstanceState::Active && rec.state != GPUParticlesKernel::InstanceState::Draining) ||
				!rec.contactSlab.valid)
				continue;
			const uint32_t quota = rec.EffectiveQuota();
			const uint32_t expectedBegin = dynamicContactBase + rec.contactSlab.offset;
			if (quota == 0u || entry.quota != quota || entry.begin != expectedBegin ||
				!RangeFits(entry.begin, quota, totalContactSlots) ||
				!RangeFits(rec.slab.slotBase, quota, bufferCapacity))
				continue;
			const EmitterDefinition* def = nullptr;
			uint32_t presetIndex = 0u;
			uint32_t variant = 0u;
			if (!resolvePreset(rec.presetName, def, presetIndex) || !variantReady(*def, presetIndex, variant) || variant != entry.variant)
				continue;

			for (uint32_t i = entry.begin; i < entry.begin + quota; ++i)
				state.particles[i] = state.ready->rows[i].particle;
			if (slot < state.dynamicContactInitializedTokens.size())
				state.dynamicContactInitializedTokens[slot] = rec.token;

			ContactPublishSpan span{};
			span.contactBase = entry.begin;
			span.slotBase = rec.slab.slotBase;
			span.quota = quota;
			span.deadCountIndex = dynamicDeadCountBase + slot;
			span.emitterIndex = DynamicInstanceBase() + slot;
			span.freeCount = entry.outFreeCount;
			span.dt = state.ready->dt;
			span.clear = 0u;
			span.birthOrientation = entry.schedule.birthOrientation;
			state.pendingPublishSpans[variant].push_back(span);

			rec.emissionClock.accumulator = entry.schedule.accumulator;
			rec.emissionClock.burstTimer = entry.schedule.timer;
			rec.emissionClock.burstsFired = entry.schedule.fired;
			rec.pendingBurstCount -= std::min(rec.pendingBurstCount, entry.schedule.manual);
			state.published = true;
			state.publishedSlots += quota;
			if (state.dynamicContactMotion.size() < kMaxDynamicInstances)
				state.dynamicContactMotion.resize(kMaxDynamicInstances);
			if (slot < state.dynamicContactMotion.size()) {
				state.dynamicContactMotion[slot].token = rec.token;
				state.dynamicContactMotion[slot].prevOrigin = float3(entry.schedule.origin.x, entry.schedule.origin.y, entry.schedule.origin.z);
				state.dynamicContactMotion[slot].nodeIdentity = entry.schedule.nodeIdentity;
				state.dynamicContactMotion[slot].initialized = true;
			}
			if (entry.schedule.hostFollowWeight > 0.0f) {
				const uint32_t simTableCapacity = staticCount + kMaxDynamicInstances;
				if (instancePoseScratch.size() < simTableCapacity) {
					GPUParticlesBatch::InstancePoseEntry defaultPose{};
					defaultPose.curRot[3] = 1.0f;
					defaultPose.prevRot[3] = 1.0f;
					instancePoseScratch.resize(simTableCapacity, defaultPose);
				}
				const uint32_t gid = DynamicInstanceBase() + slot;
				auto& pose = instancePoseScratch[gid];
				pose.curPos[0] = entry.schedule.origin.x;
				pose.curPos[1] = entry.schedule.origin.y;
				pose.curPos[2] = entry.schedule.origin.z;
				pose.curPos[3] = -1.0f;
				pose.curRot[0] = entry.schedule.hostFollowVelWS.x;
				pose.curRot[1] = entry.schedule.hostFollowVelWS.y;
				pose.curRot[2] = entry.schedule.hostFollowVelWS.z;
				pose.curRot[3] = entry.schedule.hostFollowWeight;
				pose.prevPos[0] = entry.schedule.origin.x;
				pose.prevPos[1] = entry.schedule.origin.y;
				pose.prevPos[2] = entry.schedule.origin.z;
				pose.prevPos[3] = 1.0f;
				pose.prevRot[0] = entry.schedule.hostFollowFalloff;
				pose.prevRot[1] = state.ready->dt;
				pose.prevRot[2] = 0.0f;
				pose.prevRot[3] = 0.0f;
				state.publishedContactFollowIds.push_back(gid);
				state.contactPoseDirty = true;
			}
		}
	}

	// Buffer TriggerEvent bursts even while an async Contact batch is in flight (!state.building),
	// matching static Contact's nativeContactBursts behavior so SpellCast/Hit events are never dropped.
	if (a_native) {
		for (uint32_t slot = 0; slot < static_cast<uint32_t>(mutableInstances.size()); ++slot) {
			auto& rec = mutableInstances[slot];
			if (rec.state != GPUParticlesKernel::InstanceState::Active || !rec.overrides.active ||
				rec.simBackend != GPUParticlesKernel::SimBackend::CpuNativePick || !rec.contactSlab.valid)
				continue;
			const EmitterDefinition* def = nullptr;
			uint32_t presetIndex = 0u;
			if (!resolvePreset(rec.presetName, def, presetIndex) || !def->burstCount || !def->triggerEvent)
				continue;
			RE::ObjectRefHandle dynSource{};
			if (rec.hostKind != GPUParticlesKernel::HostKind::WorldPosition && !rec.overrides.hasWorldPos && rec.targetHandle != 0u) {
				std::memcpy(&dynSource, &rec.targetHandle, sizeof(uint32_t));
			}
			if (def->triggerEvent.kind == GPUParticlesNativeInputs::TriggerEvent::AnimEvent && dynSource)
				EnsureActorAnimEventSink(dynSource);
			const uint32_t sceneEventBursts = a_native->ManualBursts(def->triggerEvent, dynSource);
			if (sceneEventBursts > 0u) {
				const uint64_t totalPending = static_cast<uint64_t>(rec.pendingBurstCount) +
					static_cast<uint64_t>(sceneEventBursts) * static_cast<uint64_t>(def->burstCount);
				rec.pendingBurstCount = static_cast<uint32_t>(std::min<uint64_t>(totalPending, UINT32_MAX));
			}
		}
	}

	if (!state.building)
		return;

	const float stepDt = state.building->dt;
	for (uint32_t slot = 0; slot < static_cast<uint32_t>(mutableInstances.size()); ++slot) {
		auto& rec = mutableInstances[slot];
		if ((rec.state != GPUParticlesKernel::InstanceState::Active && rec.state != GPUParticlesKernel::InstanceState::Draining) ||
			rec.simBackend != GPUParticlesKernel::SimBackend::CpuNativePick ||
			!rec.contactSlab.valid)
			continue;

		const EmitterDefinition* def = nullptr;
		uint32_t presetIndex = 0u;
		uint32_t variant = 0u;
		if (!resolvePreset(rec.presetName, def, presetIndex) || !variantReady(*def, presetIndex, variant))
			continue;
		if (def->shape.type == ShapeType::PointCloud && def->shape.contactPoints.empty())
			continue;

		const uint32_t quota = rec.EffectiveQuota();
		const uint32_t begin = dynamicContactBase + rec.contactSlab.offset;
		if (quota == 0u || quota > rec.contactSlab.count || !RangeFits(begin, quota, totalContactSlots))
			continue;

		if (slot < state.dynamicContactInitializedTokens.size() && state.dynamicContactInitializedTokens[slot] != rec.token) {
			std::fill(state.particles.begin() + begin, state.particles.begin() + begin + quota, Particle{});
			state.dynamicContactInitializedTokens[slot] = rec.token;
		}

		const uint32_t globalInstanceId = DynamicInstanceBase() + slot;
		float3 worldPos{};
		float3 prevPos{};
		float3 resolvedDirection = def->direction;
		float3 resolvedGravity = def->gravity;
		GPUParticlesContact::Vec3 inheritedVelocity{};
		const void* curNodeId = nullptr;
		if (!ResolveDynamicHostPosition(rec, worldPos, nullptr, &curNodeId)) {
			if (globalInstanceId < dynamicSimDataScratch.size()) {
				const auto& sim = dynamicSimDataScratch[globalInstanceId];
				worldPos = float3(sim.positionAndRadius[0], sim.positionAndRadius[1], sim.positionAndRadius[2]);
			} else {
				continue;
			}
		}
		if (globalInstanceId < dynamicSimDataScratch.size()) {
			const auto& sim = dynamicSimDataScratch[globalInstanceId];
			resolvedDirection = float3(sim.directionAndSpeedMin[0], sim.directionAndSpeedMin[1], sim.directionAndSpeedMin[2]);
			resolvedGravity = float3(sim.gravityAndSpeedMax[0], sim.gravityAndSpeedMax[1], sim.gravityAndSpeedMax[2]);
			inheritedVelocity = { sim.nativeBirthVelocity[0], sim.nativeBirthVelocity[1], sim.nativeBirthVelocity[2] };
		}
		if (state.dynamicContactMotion.size() < kMaxDynamicInstances)
			state.dynamicContactMotion.resize(kMaxDynamicInstances);
		auto& motionState = state.dynamicContactMotion[slot];
		const bool hasMotionPrev = (motionState.token == rec.token && motionState.initialized);
		const float3 rawPrevPos = hasMotionPrev ? motionState.prevOrigin : worldPos;
		const HostMotionResult motion = EvaluateHostMotion(
			worldPos, rawPrevPos, hasMotionPrev, stepDt,
			curNodeId, motionState.nodeIdentity, float3{});
		prevPos = motion.effectivePrevPos;
		const float travelDistance = motion.travelDistance;
		const float surfaceArea = def->spawnRateArea > 0.0f ? ResolveEmissionSurfaceArea(*def, presetIndex) : 0.0f;
		const auto prevClock = rec.emissionClock;
		uint32_t manualBursts = 0u;
		uint32_t requested = 0u;
		uint32_t pointBurstCount = 0u;
		float burstTime = 1.0f;
		if (rec.state == GPUParticlesKernel::InstanceState::Active && rec.overrides.active) {
			manualBursts = rec.pendingBurstCount;
			const uint64_t manualCount = static_cast<uint64_t>(manualBursts);
			const auto sched = AdvanceEmissionSchedule(
				*def, rec.emissionClock, stepDt, travelDistance, surfaceArea,
				rec.overrides.rateScale, quota, manualCount);
			requested = sched.totalSpawnCount;
			pointBurstCount = sched.pointBurstCount;
			burstTime = sched.burstTime;
		}
		const auto nextClock = rec.emissionClock;
		rec.emissionClock = prevClock;

		float3 safeFollowDelta{};
		float effectiveFollowWeight = 0.0f;
		if (def->hostFollowWeight > 0.0f && stepDt > 1e-4f && hasMotionPrev && !motion.discontinuous) {
			const float3 rawDelta = worldPos - prevPos;
			const float lenSq = rawDelta.LengthSquared();
			if (std::isfinite(lenSq) && lenSq <= def->hostFollowMaxStep * def->hostFollowMaxStep) {
				safeFollowDelta = rawDelta;
				effectiveFollowWeight = def->hostFollowWeight;
			}
		}

		Work::Input input{};
		input.instanceToken = rec.token;
		input.emitterIndex = globalInstanceId;
		input.deadCountIndex = dynamicDeadCountBase + slot;
		input.slotBase = rec.slab.slotBase;
		input.begin = begin;
		input.quota = quota;
		input.variant = variant;
		input.config = def->contact;
		input.forces = {
			ToContact(resolvedGravity),
			def->drag,
			def->axialAccel,
			def->turbulenceStrength,
			def->turbulenceFreq,
			ToContact(frameWorldWind),
			def->windScale,
			def->effectiveAirDrag,
			ToContact(safeFollowDelta),
			effectiveFollowWeight,
			def->hostFollowFalloff
		};
		input.schedule.accumulator = nextClock.accumulator;
		input.schedule.timer = nextClock.burstTimer;
		input.schedule.fired = nextClock.burstsFired;
		input.schedule.manual = manualBursts;
		input.schedule.origin = ToContact(worldPos);
		input.schedule.nodeIdentity = curNodeId;
		input.schedule.hostFollowVelWS = (stepDt > 1e-4f && effectiveFollowWeight > 0.0f) ?
			Vec3{ safeFollowDelta.x / stepDt, safeFollowDelta.y / stepDt, safeFollowDelta.z / stepDt } :
			Vec3{};
		input.schedule.hostFollowWeight = effectiveFollowWeight;
		input.schedule.hostFollowFalloff = def->hostFollowFalloff;
		const auto saved = variant == 1u && globalInstanceId < crossSnapshot.size()
			? crossSnapshot[globalInstanceId].baseOrientation
			: (variant >= 2u && meshRuntime && globalInstanceId < meshRuntime->frameMetadata.size()
				? meshRuntime->frameMetadata[globalInstanceId].frameOrientation
				: GPUParticlesCross::Quaternion{});
		input.schedule.birthOrientation = { saved.x, saved.y, saved.z, saved.w };

		std::array<float, 4> dynShapeQuat{ 0.0f, 0.0f, 0.0f, 0.0f };
		if (globalInstanceId < dynamicSimDataScratch.size()) {
			const auto& sim = dynamicSimDataScratch[globalInstanceId];
			dynShapeQuat = { sim.shapeOrientation[0], sim.shapeOrientation[1], sim.shapeOrientation[2], sim.shapeOrientation[3] };
		}
		const BirthInput birth{
			.previousOrigin = ToContact(prevPos),
			.origin = ToContact(worldPos),
			.direction = ToContact(resolvedDirection),
			.halfExtents = ToContact(def->shape.halfExtents),
			.shape = static_cast<Shape>(def->shape.type),
			.shapeMode = def->shape.mode,
			.radius = def->radius,
			.height = def->shape.height,
			.scale = ToContact(def->shape.scale),
			.jitter = def->shape.jitter,
			.surfaceBias = def->shape.surfaceBias,
			.spread = def->spread,
			.speedMin = def->speedMin,
			.speedMax = def->speedMax,
			.lifeMin = def->lifeMin,
			.lifeMax = def->lifeMax,
			.points = def->shape.contactPoints,
			.inheritedVelocity = inheritedVelocity,
			.sizeJitter = def->sizeJitter,
			.sizeJitterRange = def->sizeJitterRange,
			.shapeOrientation = dynShapeQuat,
			.velocityMode = static_cast<uint32_t>(def->velocityMode),
			.hostFollowWeight = effectiveFollowWeight
		};

		uint32_t birthIndex = 0;
		for (uint32_t i = 0; i < quota; ++i) {
			const uint32_t n = begin + i;
			auto& row = state.building->rows[n];
			row = { .particle = state.particles[n] };
			if (row.particle.maxLife <= 0.0f && birthIndex < requested)
				row = Birth(birth, globalInstanceId, rec.slab.slotBase + i, updateTiming.frameIndex, birthIndex++, requested, stepDt, pointBurstCount, burstTime);
			input.active |= row.particle.maxLife > 0.0f;
		}
		if (input.active)
			state.building->inputs.push_back(std::move(input));
		else {
			rec.emissionClock = nextClock;
			motionState.token = rec.token;
			motionState.prevOrigin = worldPos;
			motionState.nodeIdentity = curNodeId;
			motionState.initialized = true;
		}
	}
}

void GPUParticles::FinishNativeContactFrame()
{
	using namespace GPUParticlesContact;
	const uint32_t totalContactSlots = TotalContactSlots();
	if (totalContactSlots == 0 || !nativeContact) return;
	auto& state = *nativeContact;
	if (state.contactPoseDirty) {
		const uint32_t simTableCapacity = static_cast<uint32_t>(emitters.size()) + kMaxDynamicInstances;
		if (instancePoseScratch.size() < simTableCapacity) {
			GPUParticlesBatch::InstancePoseEntry defaultPose{};
			defaultPose.curRot[3] = 1.0f;
			defaultPose.prevRot[3] = 1.0f;
			instancePoseScratch.resize(simTableCapacity, defaultPose);
		}
		if (GPUParticlesBatch::EnsureDynamicStructuredBuffer<GPUParticlesBatch::InstancePoseEntry>(
				instancePoseBuffer, instancePoseCapacity, simTableCapacity, "GPUParticles::InstancePoses")) {
			GPUParticlesBatch::UploadDynamicStructuredBuffer<GPUParticlesBatch::InstancePoseEntry>(
				*instancePoseBuffer, std::span<const GPUParticlesBatch::InstancePoseEntry>(instancePoseScratch),
				GPUParticlesBatch::DynamicTailPolicy::ZeroUnused);
		}
		state.lastPublishedContactFollowIds = std::move(state.publishedContactFollowIds);
		state.publishedContactFollowIds.clear();
		state.contactPosePublishedLastFrame = true;
		state.contactPoseDirty = false;
	} else if (state.contactPosePublishedLastFrame && !poseTableUploadedThisFrame) {
		GPUParticlesBatch::InstancePoseEntry defaultPose{};
		defaultPose.curRot[3] = 1.0f;
		defaultPose.prevRot[3] = 1.0f;
		for (uint32_t id : state.lastPublishedContactFollowIds) {
			if (id < instancePoseScratch.size())
				instancePoseScratch[id] = defaultPose;
		}
		if (instancePoseBuffer && !instancePoseScratch.empty()) {
			GPUParticlesBatch::UploadDynamicStructuredBuffer<GPUParticlesBatch::InstancePoseEntry>(
				*instancePoseBuffer, std::span<const GPUParticlesBatch::InstancePoseEntry>(instancePoseScratch),
				GPUParticlesBatch::DynamicTailPolicy::ZeroUnused);
		}
		state.lastPublishedContactFollowIds.clear();
		state.contactPosePublishedLastFrame = false;
	}
	for (uint32_t v = 0u; v < static_cast<uint32_t>(state.pendingPublishSpans.size()); ++v) {
		auto& spans = state.pendingPublishSpans[v];
		if (!spans.empty()) {
			DispatchNativeContactBatch(v, spans, true);
			spans.clear();
		}
	}
	if (state.ready) {
		// A closed menu must not hide the performance samples. Rate-limit on elapsed frames,
		// not residue modulo 60: on alternating frames the modulus may never be reached.
		const auto frame = globals::state->frameCount;
		if (state.ShouldSample(frame, state.publishedSlots != 0))
			LogSample(*state.ready, frame, state.publishedSlots, state.publishedSlots ? "published" : "not_published");
		state.recycled = std::move(state.ready);
	}
	auto request = std::move(state.building);
	if (!request || state.pending) return;
	if (request->inputs.empty()) {
		if (!state.recycled) state.recycled = std::move(request);
		return;
	}
	std::sort(request->inputs.begin(), request->inputs.end(), [](const Work::Input& a, const Work::Input& b) {
		return a.begin < b.begin;
	});
	state.accumulatedDt = 0.0f;
	const auto* tasks = SKSE::GetTaskInterface();
	if (!tasks || std::none_of(request->inputs.begin(), request->inputs.end(), [](const Work::Input& input) { return input.active; })) {
		if (!state.recycled) state.recycled = std::move(request);
		return;
	}
	try {
		state.pending = request;
		tasks->AddTask([request = std::move(request)] { RunGameContact(request); });
	} catch (...) { state.pending.reset(); }
}

void GPUParticles::StepNativeContactBackend(float a_deltaTime, const GPUParticlesNativeInputs::Inputs::Update& a_native)
{
	using namespace GPUParticlesContact;
	if (TotalContactSlots() == 0 && !nativeContact)
		return;

	if (!PrepareNativeContactFrame(a_deltaTime, false))
		throw std::runtime_error("native collision publication revoked before pool recovery");

	auto* context = globals::d3d::context;
	for (size_t emitterIndex = 0; emitterIndex < emitters.size(); ++emitterIndex) {
		auto& definition = emitters[emitterIndex];
		if (definition.contactBase == UINT32_MAX)
			continue;

		const uint32_t quota = definition.quota;
		const bool isMesh = definition.renderMode == RenderMode::Mesh;
		const bool updateMesh = isMesh && MeshReady(static_cast<uint32_t>(emitterIndex));
		if (isMesh && !updateMesh) {
			definition.pendingManualBursts = 0;
			definition.lastSpawnCount = 0;
			continue;
		}
		std::optional<GPUParticlesRibbon::ProducerBindings> meshBindings;
		if (updateMesh) {
			meshBindings.emplace(context, std::array<ID3D11Resource*, 5>{
				particleBuffer->resource.get(),
				deadListBuffer->resource.get(),
				deadCountBuffer->resource.get(),
				meshRuntime->states->WritableResources()[0],
				nullptr
			});
		}

		const bool isCross = definition.renderMode == RenderMode::CrossBillboard;
		bool updateCross = isCross && quota != 0 && CrossReady();
		if (updateCross) {
			try {
				crossEmitterCB->Update(crossSnapshot[emitterIndex]);
				ID3D11Buffer* crossConstant = crossEmitterCB->CB();
				context->CSSetConstantBuffers(2, 1, &crossConstant);
				ID3D11UnorderedAccessView* crossOutput = crossStateBuffer->uav.get();
				context->CSSetUnorderedAccessViews(3, 1, &crossOutput, nullptr);
			} catch (const std::exception& error) {
				crossAvailable = false;
				updateCross = false;
				logger::error("[GPU Particles] Cross emitter upload failed: {}; Cross disabled until matching pool rebuild", error.what());
			}
		}

		if (quota == 0)
			continue;

		const auto source = (definition.sourceVelocityScale != 0.0f ||
			(definition.burstCount && static_cast<bool>(definition.triggerEvent))) ?
			NativeEmitterSource(definition) : RE::ObjectRefHandle{};
		if (definition.triggerEvent.kind == GPUParticlesNativeInputs::TriggerEvent::AnimEvent && source)
			EnsureActorAnimEventSink(source);
		const uint32_t sceneEventBursts = definition.burstCount ? a_native.ManualBursts(definition.triggerEvent, source) : 0u;
		const auto nativeSource = a_native.TicketFor(source);
		definition.nativeContactBursts.Observe(nativeSource, sceneEventBursts);

		const uint32_t index = static_cast<uint32_t>(emitterIndex);
		const bool matched = !updateMesh || (meshRuntime && meshRuntime->committed && meshRuntime->states &&
			meshRuntime->states->Ready(meshMainGeneration, updateTiming.frameIndex));
		if ((!isCross || updateCross) && matched) {
			AdvanceNativeContactEmitter(definition, index, updateMesh ? 2u : updateCross ? 1u : 0u, a_deltaTime,
				a_native.InheritedVelocity(source, definition.sourceVelocityScale), nativeSource);
		}
		if (updateCross) {
			ID3D11UnorderedAccessView* empty = nullptr;
			ID3D11Buffer* emptyConstant = nullptr;
			context->CSSetUnorderedAccessViews(3, 1, &empty, nullptr);
			context->CSSetConstantBuffers(2, 1, &emptyConstant);
		}
	}

	if (tier1ContactSlots != 0)
		AdvanceDynamicContactInstances(a_deltaTime, &a_native);

	if (TotalContactSlots() != 0)
		FinishNativeContactFrame();

	// Compute tight CPU bounding sphere for Contact emitters targeting LocalLightAtlas3D.
	// Zero shader/UAV changes: Contact slots keep LocalAtlasBoundsU32 == 0xFFFFFFFF so LightProxyBakeCS
	// consumes frameLocalAtlasSlots[slot].fallbackCenterRadius directly.
	if (nativeContact && TotalContactSlots() != 0) {
		bool addedNewAtlasSlot = false;
		const uint32_t totalSlots = TotalContactSlots();
		auto updateContactLocalAtlasBounds = [&](uint32_t globalInstanceId, const EmitterDefinition& def,
			uint32_t begin, uint32_t quota, const float3& fallbackOrigin) {
			if (quota == 0u || def.renderMode == RenderMode::Volume || def.renderMode == RenderMode::Mesh ||
				def.litAmount <= 0.0f || def.sceneLight.lightCacheMode != 3u || !RangeFits(begin, quota, totalSlots))
				return;

			float3 minP(FLT_MAX, FLT_MAX, FLT_MAX);
			float3 maxP(-FLT_MAX, -FLT_MAX, -FLT_MAX);
			bool hasLive = false;
			for (uint32_t i = begin; i < begin + quota; ++i) {
				const auto& p = nativeContact->particles[i];
				if (p.maxLife <= 0.0f)
					continue;
				const float pad = std::max(p.size, 0.0f);
				minP.x = std::min(minP.x, p.position.x - pad);
				minP.y = std::min(minP.y, p.position.y - pad);
				minP.z = std::min(minP.z, p.position.z - pad);
				maxP.x = std::max(maxP.x, p.position.x + pad);
				maxP.y = std::max(maxP.y, p.position.y + pad);
				maxP.z = std::max(maxP.z, p.position.z + pad);
				hasLive = true;
			}

			float3 center = fallbackOrigin;
			float radius = 32.0f;
			if (hasLive) {
				center = (minP + maxP) * 0.5f;
				radius = std::max((maxP - minP).Length() * 0.5f, 16.0f);
			} else {
				const float maxExt = std::max({ def.shape.halfExtents.x, def.shape.halfExtents.y, def.shape.halfExtents.z, def.radius });
				radius = std::max(maxExt + std::max(def.speedMax, 0.0f) * std::max(def.lifeMax, 0.0f), 32.0f);
			}

			if (globalInstanceId < instanceLocalAtlasSlotPlusOne.size() && instanceLocalAtlasSlotPlusOne[globalInstanceId] > 0u) {
				const uint32_t slotIdx = instanceLocalAtlasSlotPlusOne[globalInstanceId] - 1u;
				if (slotIdx < frameLocalAtlasSlots.size()) {
					frameLocalAtlasSlots[slotIdx].fallbackCenterRadius[0] = center.x;
					frameLocalAtlasSlots[slotIdx].fallbackCenterRadius[1] = center.y;
					frameLocalAtlasSlots[slotIdx].fallbackCenterRadius[2] = center.z;
					frameLocalAtlasSlots[slotIdx].fallbackCenterRadius[3] = radius;
				}
			} else if (frameLocalAtlasSlots.size() < GPUParticlesLightProxy::kMaxLocalAtlasSlots) {
				if (instanceLocalAtlasSlotPlusOne.size() <= globalInstanceId)
					instanceLocalAtlasSlotPlusOne.resize(static_cast<size_t>(globalInstanceId) + 1u, 0u);
				const uint32_t slotIdx = static_cast<uint32_t>(frameLocalAtlasSlots.size());
				GPUParticlesLightProxy::LocalAtlasSlotInput slotInput{};
				slotInput.fallbackCenterRadius[0] = center.x;
				slotInput.fallbackCenterRadius[1] = center.y;
				slotInput.fallbackCenterRadius[2] = center.z;
				slotInput.fallbackCenterRadius[3] = radius;
				slotInput.config[0] = globalInstanceId;
				slotInput.config[1] = def.sceneLight.receiveParticleLights;
				slotInput.config[2] = def.sceneLight.receiveLightMask;
				slotInput.config[3] = 0u;
				frameLocalAtlasSlots.push_back(slotInput);
				instanceLocalAtlasSlotPlusOne[globalInstanceId] = slotIdx + 1u;
				addedNewAtlasSlot = true;
			}
		};

		for (uint32_t ei = 0; ei < static_cast<uint32_t>(emitters.size()); ++ei) {
			const auto& def = emitters[ei];
			if (def.contactBase == UINT32_MAX)
				continue;
			updateContactLocalAtlasBounds(ei, def, def.contactBase, def.quota, def.previousWorldPosition);
		}

		const auto& instances = runtimeKernel.Instances();
		const uint32_t dynamicContactBase = nativeContactSlots;
		for (uint32_t slot = 0; slot < static_cast<uint32_t>(instances.size()); ++slot) {
			const auto& rec = instances[slot];
			if ((rec.state != GPUParticlesKernel::InstanceState::Active && rec.state != GPUParticlesKernel::InstanceState::Draining) ||
				rec.simBackend != GPUParticlesKernel::SimBackend::CpuNativePick || !rec.contactSlab.valid)
				continue;
			const EmitterDefinition* def = nullptr;
			for (const auto& e : emitters) {
				if (e.name == rec.presetName) {
					def = &e;
					break;
				}
			}
			if (!def)
				continue;
			const float3 fallbackOrigin = rec.hasLastWorldPos ?
				float3(rec.lastWorldPos[0], rec.lastWorldPos[1], rec.lastWorldPos[2]) : def->position;
			updateContactLocalAtlasBounds(
				DynamicInstanceBase() + slot, *def, dynamicContactBase + rec.contactSlab.offset, rec.EffectiveQuota(), fallbackOrigin);
		}

		if (addedNewAtlasSlot && globals::d3d::device && globals::d3d::context) {
			lightProxy.PrepareLocalAtlasReduction(
				globals::d3d::device, globals::d3d::context, instanceLocalAtlasSlotPlusOne, true);
		}
	}
}
