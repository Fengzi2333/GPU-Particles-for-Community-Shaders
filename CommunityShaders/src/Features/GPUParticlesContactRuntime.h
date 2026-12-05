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
	++state.revision;
	state.allocationFailed = false;
	if (clearRanges) {
		state.resetRanges |= state.published;
		std::fill(state.particles.begin(), state.particles.end(), GPUParticlesContact::Particle{});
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
	std::vector<GPUParticlesContact::Particle>().swap(state.particles);
	state.rows.reset();
	state.constants.reset();
	state.publishShaders = {};
	state.device = nullptr;
	state.attempted = state.published = state.resetRanges = false;
}

bool GPUParticles::PublishNativeContact(const EmitterData& emitter, uint32_t contactBase, uint32_t variant, float dt, uint32_t freeCount, bool clear,
	const std::array<float, 4>& birthOrientation)
{
	auto& state = *nativeContact;
	auto* context = globals::d3d::context;
	using namespace GPUParticlesContact;
	static_assert(PublishGroups(kMaxParticleCapacity) <= D3D11_CS_DISPATCH_MAX_THREAD_GROUPS_PER_DIMENSION);
	static_assert(uint64_t(kMaxParticleCapacity) * sizeof(Row) <= UINT32_MAX);
	const auto quota = emitter.maxParticles;
	if (!quota || freeCount > quota || !RangeFits(emitter.slotBase, quota, bufferCapacity) ||
		variant >= state.publishShaders.size() || !state.publishShaders[variant] || !state.constants ||
		(!clear && (!state.rows || !RangeFits(contactBase, quota, static_cast<uint32_t>(state.particles.size()))))) return false;
	struct alignas(16) PublishData { uint4 range; float4 time, orientation; };
	static_assert(sizeof(PublishData) == 48);
	try {
		emitterCB->Update(emitter);
		state.constants->Update(PublishData{ uint4(contactBase, emitter.maxParticles, freeCount, clear ? 1u : 0u), float4(dt, 0, 0, 0),
			float4(birthOrientation[0], birthOrientation[1], birthOrientation[2], birthOrientation[3]) });
	} catch (...) { return false; }
	// t0 and b0/b1 are covered by the outer UpdateBindings; restore the added b7 here.
	winrt::com_ptr<ID3D11Buffer> previous;
	context->CSGetConstantBuffers(7, 1, previous.put());
	ID3D11Buffer* current = state.constants->CB();
	ID3D11Buffer* constants[]{ emitterCB->CB(), perFrameCB->CB() };
	ID3D11ShaderResourceView* rows = clear ? nullptr : state.rows->srv.get();
	ID3D11UnorderedAccessView* main = particleBuffer->uav.get();
	ID3D11UnorderedAccessView* count = deadCountBuffer->uav.get();
	context->CSSetConstantBuffers(0, 2, constants);
	context->CSSetConstantBuffers(7, 1, &current);
	context->CSSetShaderResources(0, 1, &rows);
	context->CSSetUnorderedAccessViews(0, 1, &main, nullptr);
	context->CSSetUnorderedAccessViews(2, 1, &count, nullptr);
	context->CSSetShader(state.publishShaders[variant].get(), nullptr, 0);
	context->Dispatch(PublishGroups(quota), 1, 1);
	ID3D11UnorderedAccessView* empty = nullptr;
	ID3D11ShaderResourceView* emptyRows = nullptr;
	context->CSSetUnorderedAccessViews(0, 1, &empty, nullptr);
	context->CSSetUnorderedAccessViews(2, 1, &empty, nullptr);
	context->CSSetShaderResources(0, 1, &emptyRows);
	current = previous.get();
	context->CSSetConstantBuffers(7, 1, &current);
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
	if (nativeContactSlots == 0) {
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
	if (state.device.get() != device) {
		InvalidateNativeContact(true);
		state.rows.reset(); state.constants.reset(); state.publishShaders = {};
		state.device.copy_from(device);
		state.attempted = false;
	}
	if (state.scene != scene || state.pool != pool) {
		InvalidateNativeContact(true);
		state.scene = scene;
		state.pool = pool;
	}
	state.ready.reset();
	state.building.reset();
	state.publishedSlots = 0;
	const Ticket now{ scene, pool, state.revision, frame };
	const bool advancing = !paused && dt > 0.0f && std::isfinite(dt);
	if (state.pending && state.pending->complete.load(std::memory_order_acquire)) {
		auto finished = std::move(state.pending);
		if (finished->Matches(nativeContactSlots, nativeContactEmitters)) {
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
		state.publishShaders = {};
		try {
			if (nativeContactSlots > bufferCapacity) throw std::runtime_error("contact range exceeds current particle pool");
			state.particles.assign(nativeContactSlots, Particle{});
			constexpr auto path = L"Data\\Shaders\\GPUParticles\\NativeContactPublishCS.hlsl";
			state.publishShaders[0].attach(static_cast<ID3D11ComputeShader*>(Util::CompileShader(path, {}, "cs_5_0")));
			bool cross = false, mesh = false, opaque = false;
			for (const auto& emitter : emitters) {
				if (emitter.contactBase == UINT32_MAX) continue;
				cross |= emitter.renderMode == RenderMode::CrossBillboard;
				mesh |= emitter.renderMode == RenderMode::Mesh && emitter.blendMode != BlendMode::Opaque;
				opaque |= emitter.renderMode == RenderMode::Mesh && emitter.blendMode == BlendMode::Opaque;
			}
			if (cross) state.publishShaders[1].attach(static_cast<ID3D11ComputeShader*>(Util::CompileShader(path, { { "GPUPARTICLES_CROSS_BILLBOARD", "1" } }, "cs_5_0")));
			if (mesh) state.publishShaders[2].attach(static_cast<ID3D11ComputeShader*>(Util::CompileShader(path, { { "GPUPARTICLES_MESH", "1" } }, "cs_5_0")));
			if (opaque) state.publishShaders[3].attach(static_cast<ID3D11ComputeShader*>(Util::CompileShader(path, { { "GPUPARTICLES_MESH", "1" }, { "GPUPARTICLES_MESH_HISTORY", "1" } }, "cs_5_0")));
			if (!state.publishShaders[0] || (cross && !state.publishShaders[1]) || (mesh && !state.publishShaders[2]) || (opaque && !state.publishShaders[3]))
				throw std::runtime_error("publication shader missing");
			state.constants = std::make_unique<ConstantBuffer>(ConstantBufferDesc(48), "GPUParticles::ContactPublishCB");
			const auto desc = StructuredBufferDesc<Row>(uint64_t(nativeContactSlots), false, true);
			state.rows = std::make_unique<Buffer>(desc, nullptr, "GPUParticles::ContactRows");
			D3D11_SHADER_RESOURCE_VIEW_DESC view{};
			view.Format = DXGI_FORMAT_UNKNOWN;
			view.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
			view.Buffer.NumElements = nativeContactSlots;
			state.rows->CreateSRV(view);
			logger::info("[GPUParticles Contact] mode=NativePickFullQuery slots={} emitters={} ABI=96B slot_limit=shared_pool query_budget_us=0 stage=ready",
				nativeContactSlots, nativeContactEmitters);
		} catch (...) {
			state.rows.reset();
			logger::warn("[GPUParticles Contact] publication unavailable for {} slots; opt-in emitters are not sent through the legacy simulation", nativeContactSlots);
		}
	}
	if (state.resetRanges) {
		// Use the plain clear variant even if a former Cross/Mesh producer is unavailable.
		// No live main slot remains; every subsequent birth overwrites its sidecar/history.
		for (uint32_t index = 0; index < emitters.size(); ++index) {
			auto& definition = emitters[index];
			if (definition.contactBase == UINT32_MAX) continue;
			EmitterData emitter{};
			emitter.emitterIndex = index;
			emitter.slotBase = definition.slotBase;
			emitter.maxParticles = definition.quota;
			if (!PublishNativeContact(emitter, definition.contactBase, 0, 0, definition.quota, true)) {
				// Prevent a logically revoked publication reaching L4/draw consumers.
				particlePoolRebuildPending = true;
				return false;
			}
			definition.emitterInitialized = false;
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
	if (!scene || !state.rows || state.pending || !advancing) return true;
	try {
		if (state.recycled && state.recycled->Matches(nativeContactSlots, nativeContactEmitters)) {
			state.building = std::move(state.recycled);
		} else if (!state.allocationFailed) {
			state.building = std::make_shared<Work>(nativeContactSlots, nativeContactEmitters);
		}
		if (state.building) state.building->Begin(now, dt);
	} catch (...) {
		state.allocationFailed = true;
		logger::warn("[GPUParticles Contact] cannot allocate CPU batch for {} slots; pending output remains governed by the current ticket", nativeContactSlots);
	}
	return true;
}

void GPUParticles::AdvanceNativeContactEmitter(EmitterDefinition& definition, uint32_t emitterIndex, uint32_t variant, float dt,
	GPUParticlesNativeInputs::Velocity inheritedVelocity, GPUParticlesNativeInputs::SourceTicket nativeSource)
{
	using namespace GPUParticlesContact;
	definition.lastSpawnCount = 0;
	if (!nativeContact || !nativeContact->rows || !nativeContact->publishShaders[variant]) return;
	auto& state = *nativeContact;
	const uint32_t begin = definition.contactBase, quota = definition.quota, inputIndex = definition.contactInput;
	if (!quota || !RangeFits(begin, quota, nativeContactSlots) || inputIndex >= nativeContactEmitters) return;
	if (definition.shape.type == ShapeType::PointCloud && definition.shape.contactPoints.empty()) return;
	const auto origin = ResolveWorldOrigin(definition);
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
	};
	const auto* ready = state.ready && state.ready->HasInput(inputIndex, begin, quota) ? state.ready.get() : nullptr;
	if (ready) {
		const auto& submitted = ready->inputs[inputIndex].schedule.nativeSource;
		if (submitted && (submitted != nativeSource || !GPUParticlesNativeInputs::Inputs::Get().IsCurrent(submitted)))
			ready = nullptr; // Do not commit obsolete native births or consume the current emitter's queued requests.
	}
	if (ready) {
		uint32_t freeCount = 0, births = 0;
		for (uint32_t i = begin; i < begin + quota; ++i) {
			const auto& row = ready->rows[i];
			freeCount += row.particle.maxLife <= 0.0f ? 1u : 0u;
			births += row.birth;
		}
		const auto& schedule = ready->inputs[inputIndex].schedule;
		if (state.scene.epoch != sceneEpoch.load(std::memory_order_acquire)) {
			InvalidateNativeContact(true);
			throw std::runtime_error("native collision scene revoked during publication");
		}
		if (!PublishNativeContact(BuildEmitterData(definition, origin, emitterIndex, definition.slotBase, 0), begin, variant,
			ready->dt, freeCount, false, schedule.birthOrientation)) return;
		for (uint32_t i = begin; i < begin + quota; ++i) state.particles[i] = ready->rows[i].particle;
		commitSchedule(schedule);
		state.published = true;
		state.publishedSlots += quota;
		definition.lastSpawnCount = births;
	}
	if (!state.building) return;
	const float travel = (origin - definition.previousWorldPosition).Length();
	if (!std::isfinite(travel) || !std::isfinite(definition.emissionAccumulator +
		std::max(definition.spawnRate, 0.0f) * dt + std::max(definition.spawnRateDistance, 0.0f) * travel)) return;
	// The authored rate/burst code drafts a transaction; only a publishable receipt
	// commits it. In particular a missed game-task window cannot consume BurstCycles=1.
	const float previousAccumulator = definition.emissionAccumulator, previousTimer = definition.burstTimer;
	const int32_t previousFired = definition.burstsFired;
	const uint32_t manual = definition.pendingManualBursts;
	const uint32_t nativeBursts = GPUParticlesNativeInputs::Inputs::Get().IsCurrent(nativeSource) ?
		definition.nativeContactBursts.Count() : 0;
	const uint64_t manualThisBatch = std::min<uint64_t>(uint64_t(manual) + nativeBursts, UINT32_MAX);
	const uint64_t spawned = uint64_t(ComputeSpawnCount(definition, dt, travel, quota)) +
		UpdateBurst(definition, dt) + manualThisBatch * definition.burstCount;
	auto& input = state.building->inputs[inputIndex];
	input.begin = begin;
	input.quota = quota;
	input.config = definition.contact;
	auto& schedule = input.schedule;
	schedule.accumulator = std::exchange(definition.emissionAccumulator, previousAccumulator);
	schedule.timer = std::exchange(definition.burstTimer, previousTimer);
	schedule.fired = std::exchange(definition.burstsFired, previousFired);
	schedule.manual = manual;
	schedule.origin = ToContact(origin);
	const auto saved = variant == 1u ? crossSnapshot[emitterIndex].baseOrientation :
		variant >= 2u ? meshRuntime->frameMetadata[emitterIndex].frameOrientation : GPUParticlesCross::Quaternion{};
	schedule.birthOrientation = { saved.x, saved.y, saved.z, saved.w };
	const uint32_t requested = static_cast<uint32_t>(std::min<uint64_t>(spawned, quota));
	schedule.nativeBursts = nativeBursts;
	if (nativeBursts || (requested && inheritedVelocity != GPUParticlesNativeInputs::Velocity{}))
		schedule.nativeSource = nativeSource;
	const auto emitter = BuildEmitterData(definition, origin, emitterIndex, definition.slotBase, requested);
	const BirthInput birth{ .previousOrigin = ToContact(emitter.prevPosition), .origin = ToContact(emitter.position),
		.direction = ToContact(emitter.direction), .halfExtents = ToContact(emitter.halfExtents),
		.shape = static_cast<Shape>(emitter.shapeType), .shapeMode = emitter.shapeMode,
		.radius = emitter.radius, .height = emitter.shapeHeight, .scale = ToContact(emitter.shapeScale), .jitter = emitter.shapeJitter, .surfaceBias = emitter.surfaceBias,
		.spread = emitter.spread, .speedMin = emitter.speedMinMax.x, .speedMax = emitter.speedMinMax.y,
		.lifeMin = emitter.lifeMin, .lifeMax = emitter.lifeMax, .points = definition.shape.contactPoints,
		.inheritedVelocity = { inheritedVelocity.x, inheritedVelocity.y, inheritedVelocity.z },
		.sizeJitter = definition.sizeJitter, .sizeJitterRange = definition.sizeJitterRange };
	input.gravity = ToContact(emitter.gravity);
	uint32_t birthIndex = 0;
	for (uint32_t i = 0; i < quota; ++i) {
		const uint32_t n = begin + i;
		auto& row = state.building->rows[n];
		row = { .particle = state.particles[n] }; // recycled rows must not carry the previous birth receipt
		if (row.particle.maxLife <= 0.0f && birthIndex < requested)
			row = Birth(birth, emitterIndex, definition.slotBase + i, updateTiming.frameIndex, birthIndex++, requested, dt);
		input.active |= row.particle.maxLife > 0;
	}
	// An empty emitter advances only its clocks; there is no game query to await.
	if (!input.active) commitSchedule(schedule);
}

void GPUParticles::FinishNativeContactFrame()
{
	using namespace GPUParticlesContact;
	if (nativeContactSlots == 0 || !nativeContact) return;
	auto& state = *nativeContact;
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
