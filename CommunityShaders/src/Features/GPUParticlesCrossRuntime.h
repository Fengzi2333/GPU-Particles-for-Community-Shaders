#pragma once

// Included once by GPUParticles.cpp after its dependencies.
void GPUParticles::CreateCrossShaders()
{
	if (crossShaderCompilationAttempted || !crossAvailable)
		return;
	crossShaderCompilationAttempted = true;
	try {
		const std::vector<std::pair<const char*, const char*>> defines{ { "GPUPARTICLES_CROSS_BILLBOARD", "1" } };
		crossEmitCS.attach(static_cast<ID3D11ComputeShader*>(
			Util::CompileShader(L"Data\\Shaders\\GPUParticles\\EmitCS.hlsl", defines, "cs_5_0")));
		crossSimulateCS.attach(static_cast<ID3D11ComputeShader*>(
			Util::CompileShader(L"Data\\Shaders\\GPUParticles\\SimulateCS.hlsl", defines, "cs_5_0")));
		emitBatchedCrossCS.attach(static_cast<ID3D11ComputeShader*>(
			Util::CompileShader(L"Data\\Shaders\\GPUParticles\\EmitBatchedCS.hlsl", defines, "cs_5_0")));
		simulateBatchedCrossCS.attach(static_cast<ID3D11ComputeShader*>(
			Util::CompileShader(L"Data\\Shaders\\GPUParticles\\SimulateBatchedCS.hlsl", defines, "cs_5_0")));
		crossRenderVS.attach(static_cast<ID3D11VertexShader*>(
			Util::CompileShader(L"Data\\Shaders\\GPUParticles\\RenderVS.hlsl", defines, "vs_5_0")));
		auto sorted = defines;
		sorted.push_back({ "GPUPARTICLES_SORTED_LIST", "1" });
		crossRenderVSSorted.attach(static_cast<ID3D11VertexShader*>(
			Util::CompileShader(L"Data\\Shaders\\GPUParticles\\RenderVS.hlsl", sorted, "vs_5_0")));
		if (!crossEmitCS || !crossSimulateCS || !emitBatchedCrossCS || !simulateBatchedCrossCS || !crossRenderVS || !crossRenderVSSorted)
			throw std::runtime_error("Cross variant compilation returned null");
	} catch (const std::exception& e) {
		// Baseline simulation may continue while auxiliary updates are unavailable.
		// Quarantine that generation: a later retry must rebuild both pools.
		crossAvailable = false;
		crossSnapshotValid = false;
		crossEmitCS = nullptr;
		crossSimulateCS = nullptr;
		emitBatchedCrossCS = nullptr;
		simulateBatchedCrossCS = nullptr;
		crossRenderVS = nullptr;
		crossRenderVSSorted = nullptr;
		logger::error(
			"[GPU Particles] Cross shaders unavailable: {}; no Billboard fallback; retry requires shader invalidation",
			e.what());
	}
}

void GPUParticles::CreateCrossResources()
{
	crossAvailable = false;
	crossSnapshotValid = false;
	crossStateBuffer = nullptr;
	crossProbeStaging = nullptr;
	crossEmitterBuffer = nullptr;
	crossEmitterCapacity = 0;
	crossEmitterCB = nullptr;
	crossDrawConstants.clear();
	crossRasterizer = nullptr;
	crossSnapshot.clear();
	if (++crossResourceGeneration == 0)
		++crossResourceGeneration;
	uint64_t staticCount = 0;
	bool hasCrossArchetype = false;
	for (auto& definition : emitters) {
		definition.crossAuxiliaryBase = static_cast<uint32_t>(staticCount);
		if (definition.renderMode == RenderMode::CrossBillboard) {
			hasCrossArchetype = true;
			staticCount += definition.quota;
		}
	}
	const uint32_t dynCrossSuperblocks = (dynamicSuperblocks > 0 && hasCrossArchetype) ? kDefaultDynamicCrossSuperblocks : 0u;
	const uint64_t count = staticCount + uint64_t(dynCrossSuperblocks) * GPUParticlesKernel::TwoLevelSlabAllocator::kSuperblockSlots;
	if (!count) {
		runtimeKernel.ConfigureSidecarPool(GPUParticlesKernel::SidecarKind::CrossState, 0u, 0u, sizeof(GPUParticlesCross::State));
		return;
	}
	try {
		const uint32_t initialEmitterCap = std::max<uint32_t>(static_cast<uint32_t>(emitters.size()), 64u);
		if (count * sizeof(GPUParticlesCross::State) > UINT32_MAX ||
			uint64_t(initialEmitterCap) * sizeof(GPUParticlesCross::EmitterData) > UINT32_MAX)
			throw std::overflow_error("Cross buffer ByteWidth exceeds UINT32");
		D3D11_BUFFER_DESC desc{};
		desc.Usage = D3D11_USAGE_DEFAULT;
		desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
		desc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
		desc.StructureByteStride = sizeof(GPUParticlesCross::State);
		desc.ByteWidth = static_cast<UINT>(count * desc.StructureByteStride);
		std::vector<GPUParticlesCross::State> initial(static_cast<size_t>(count));
		D3D11_SUBRESOURCE_DATA data{};
		data.pSysMem = initial.data();
		auto states = eastl::make_unique<Buffer>(desc, &data, "GPUParticles::CrossState");
		D3D11_SHADER_RESOURCE_VIEW_DESC srv{};
		srv.Format = DXGI_FORMAT_UNKNOWN;
		srv.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
		srv.Buffer.NumElements = static_cast<UINT>(count);
		states->CreateSRV(srv);
		D3D11_UNORDERED_ACCESS_VIEW_DESC uav{};
		uav.Format = DXGI_FORMAT_UNKNOWN;
		uav.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
		uav.Buffer.NumElements = static_cast<UINT>(count);
		states->CreateUAV(uav);
		desc.Usage = D3D11_USAGE_DYNAMIC;
		desc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
		desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
		desc.StructureByteStride = sizeof(GPUParticlesCross::EmitterData);
		desc.ByteWidth = static_cast<UINT>(initialEmitterCap * desc.StructureByteStride);
		auto metadata = eastl::make_unique<StructuredBuffer>(desc, initialEmitterCap,
			"GPUParticles::CrossEmitters");
		metadata->CreateSRV();
		crossEmitterCB = eastl::make_unique<ConstantBuffer>(ConstantBufferDesc<GPUParticlesCross::EmitterData>(),
			"GPUParticles::CrossEmitterCB");
		D3D11_RASTERIZER_DESC raster{};
		raster.FillMode = D3D11_FILL_SOLID;
		raster.CullMode = D3D11_CULL_NONE;
		raster.DepthClipEnable = TRUE;
		DX::ThrowIfFailed(globals::d3d::device->CreateRasterizerState(&raster, crossRasterizer.put()));
		Util::SetResourceName(crossRasterizer.get(), "GPUParticles::CrossDoubleSided");
		crossStateBuffer = std::move(states);
		crossEmitterBuffer = std::move(metadata);
		crossEmitterCapacity = initialEmitterCap;
		runtimeKernel.ConfigureSidecarPool(GPUParticlesKernel::SidecarKind::CrossState, static_cast<uint32_t>(staticCount), dynCrossSuperblocks, sizeof(GPUParticlesCross::State));
		crossAvailable = true;
		logger::info("[GPU Particles] Cross pool generation {}: {} auxiliary slots (static={} + dynamic={}) / {} bytes; rebuilt with main pool",
			crossResourceGeneration, count, staticCount,
			uint64_t(dynCrossSuperblocks) * GPUParticlesKernel::TwoLevelSlabAllocator::kSuperblockSlots,
			count * sizeof(GPUParticlesCross::State));
	} catch (const std::exception& e) {
		crossStateBuffer = nullptr;
		crossEmitterBuffer = nullptr;
		crossEmitterCapacity = 0;
		runtimeKernel.ConfigureSidecarPool(GPUParticlesKernel::SidecarKind::CrossState, 0u, 0u, sizeof(GPUParticlesCross::State));
		logger::error(
			"[GPU Particles] Cross resource generation {} unavailable: {}; Cross emission/draw disabled until matching "
			"pool rebuild; other shapes continue",
			crossResourceGeneration, e.what());
	}
}

void GPUParticles::BuildCrossSnapshot()
{
	if (!crossAvailable)
		return;
	crossSnapshotValid = false;
	try {
		const size_t staticCount = emitters.size();
		const size_t totalCount = staticCount + dynamicRenderDataScratch.size();
		GPUParticlesCross::EmitterData emptyCross{};
		emptyCross.modeParams.x = UINT32_MAX;
		crossSnapshot.assign(totalCount, emptyCross);
		for (uint32_t index = 0; index < staticCount; ++index) {
			auto& definition = emitters[index];
			auto& data = crossSnapshot[index];
			data.modeParams.x = UINT32_MAX;
			if (definition.renderMode != RenderMode::CrossBillboard)
				continue;
			const auto& c = definition.cross;
			data.modeParams = { static_cast<uint32_t>(c.source), static_cast<uint32_t>(c.updateMode), c.planeCount,
				c.arrangement };
			data.stateParams = { definition.crossAuxiliaryBase, definition.quota, definition.slotBase,
				crossResourceGeneration };
			data.axisScale = { c.axisScale.x, c.axisScale.y, c.axisScale.z, 0 };
			data.layoutAngles = { c.start, c.step, c.angle, 0 };
			data.baseOrientation = GPUParticlesCross::Euler(c.eulerDegrees);
			if (c.source == GPUParticlesCross::Source::Emitter) {
				GPUParticlesCross::Quaternion node;
				bool valid = false;
				if (definition.attachNode) {
					const auto& rotation = definition.attachNode->world.rotate;
					const auto x = rotation * RE::NiPoint3(1, 0, 0), z = rotation * RE::NiPoint3(0, 0, 1);
					valid = GPUParticlesCross::NodeOrientation({ x.x, x.y, x.z }, { z.x, z.y, z.z }, node);
				}
				if (valid)
					data.baseOrientation =
						GPUParticlesCross::Normalize(GPUParticlesCross::Multiply(node, data.baseOrientation));
				else if (!definition.crossNodeWarning) {
					definition.crossNodeWarning = true;
					logger::warn(
						"[GPU Particles] Cross emitter '{}': missing/invalid full node rotation; using configured "
					    "World "
						"orientation for this configuration generation",
						definition.fileName);
				}
			}
			data.rotationRanges = { c.randomMin, c.randomMax, c.velocityMin, c.velocityMax };
			data.velocityParams = { c.threshold, 0, 0, 0 };
			data.identityParams = { index, updateTiming.frameIndex, crossResourceGeneration, 0 };
		}
		for (const auto& p : dynamicRenderParticipants) {
			if (p.crossPlanes == 0u || p.sidecarSlabBase == GPUParticlesBatch::kSlabMetaNoSidecar ||
				p.globalInstanceId >= totalCount)
				continue;
			const auto& instances = runtimeKernel.Instances();
			if (p.slot >= instances.size())
				continue;
			const auto& rec = instances[p.slot];
			const EmitterDefinition* def = nullptr;
			for (const auto& e : emitters) {
				if (e.name == rec.presetName) {
					def = &e;
					break;
				}
			}
			if (!def || def->renderMode != RenderMode::CrossBillboard)
				continue;
			const auto& c = def->cross;
			auto& data = crossSnapshot[p.globalInstanceId];
			data.modeParams = { static_cast<uint32_t>(c.source), static_cast<uint32_t>(c.updateMode), c.planeCount,
				c.arrangement };
			data.stateParams = { p.sidecarSlabBase, p.quota, p.slotBase, crossResourceGeneration };
			data.axisScale = { c.axisScale.x, c.axisScale.y, c.axisScale.z, 0 };
			data.layoutAngles = { c.start, c.step, c.angle, 0 };
			data.baseOrientation = GPUParticlesCross::Euler(c.eulerDegrees);
			data.rotationRanges = { c.randomMin, c.randomMax, c.velocityMin, c.velocityMax };
			data.velocityParams = { c.threshold, 0, 0, 0 };
			data.identityParams = { p.globalInstanceId, updateTiming.frameIndex, crossResourceGeneration, 0 };
		}
		crossSnapshotGeneration = frameLifecycle.Generation();
		crossSnapshotValid = true;
	} catch (const std::exception& error) {
		crossAvailable = false;
		crossSnapshotValid = false;
		logger::error(
			"[GPU Particles] Cross CPU snapshot failed: {}; Cross disabled until matching pool rebuild; other shapes "
		    "continue",
			error.what());
	}
}

bool GPUParticles::CrossReady() const
{
	return crossAvailable && crossSnapshotValid && crossSnapshotGeneration == frameLifecycle.Generation() &&
	       crossSnapshot.size() >= emitters.size() && crossEmitCS && crossSimulateCS && crossRenderVS &&
	       crossRenderVSSorted;
}

bool GPUParticles::UploadCrossSnapshot(bool disableDisplayOnFailure)
{
	if (!CrossReady())
		return false;
	try {
		const uint32_t needed = static_cast<uint32_t>(crossSnapshot.size());
		if (needed == 0)
			return true;
		if (!crossEmitterBuffer || crossEmitterCapacity < needed) {
			const uint32_t newCap = std::max(needed, std::max(64u, crossEmitterCapacity * 2u));
			D3D11_BUFFER_DESC desc{};
			desc.Usage = D3D11_USAGE_DYNAMIC;
			desc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
			desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
			desc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
			desc.StructureByteStride = sizeof(GPUParticlesCross::EmitterData);
			desc.ByteWidth = static_cast<UINT>(newCap * desc.StructureByteStride);
			auto metadata = eastl::make_unique<StructuredBuffer>(desc, newCap, "GPUParticles::CrossEmitters");
			metadata->CreateSRV();
			crossEmitterBuffer = std::move(metadata);
			crossEmitterCapacity = newCap;
		}
		std::vector<GPUParticlesCross::EmitterData> upload(crossEmitterCapacity);
		for (auto& d : upload)
			d.modeParams.x = UINT32_MAX;
		std::copy(crossSnapshot.begin(), crossSnapshot.end(), upload.begin());
		crossEmitterBuffer->Update(upload.data(), crossEmitterCapacity * sizeof(GPUParticlesCross::EmitterData));
		return true;
	} catch (const std::exception& e) {
		// An optional Early shadow upload may fail without revoking the CPU
		// snapshot or the display's own opportunity to upload it later.
		if (disableDisplayOnFailure) {
			crossSnapshotValid = false;
			crossAvailable = false;
			logger::error("[GPU Particles] Cross snapshot upload failed: {}; Cross disabled until matching pool rebuild",
				e.what());
		}
		return false;
	}
}

void GPUParticles::DiagnoseCrossState(EmitterDefinition& definition, const ParticleData* particles, uint32_t firstSlot,
	uint32_t count)
{
	if (definition.renderMode != RenderMode::CrossBillboard || !crossAvailable || !crossStateBuffer ||
		definition.crossArithmeticWarning)
		return;
	try {
		if (!crossProbeStaging) {
			D3D11_BUFFER_DESC description{};
			description.Usage = D3D11_USAGE_STAGING;
			description.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
			description.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
			description.StructureByteStride = sizeof(GPUParticlesCross::State);
			description.ByteWidth = kProbeSlots * sizeof(GPUParticlesCross::State);
			crossProbeStaging = eastl::make_unique<Buffer>(description, nullptr, "GPUParticles::CrossDiagnosticWindow");
		}
		uint32_t first;
		if (!count || count > kProbeSlots ||
			!GPUParticlesCross::StateIndex(firstSlot, definition.slotBase, definition.quota,
				definition.crossAuxiliaryBase, first) ||
			count > definition.quota - (firstSlot - definition.slotBase))
			return;
		const D3D11_BOX box{ static_cast<UINT>(first * sizeof(GPUParticlesCross::State)), 0, 0,
			static_cast<UINT>((first + count) * sizeof(GPUParticlesCross::State)), 1, 1 };
		auto* context = globals::d3d::context;
		context->CopySubresourceRegion(crossProbeStaging->resource.get(), 0, 0, 0, 0, crossStateBuffer->resource.get(),
			0, &box);
		D3D11_MAPPED_SUBRESOURCE mapping{};
		if (FAILED(context->Map(crossProbeStaging->resource.get(), 0, D3D11_MAP_READ, 0, &mapping)))
			return;
		const auto* states = static_cast<const GPUParticlesCross::State*>(mapping.pData);
		uint32_t invalid = 0, live = 0;
		for (uint32_t index = 0; index < count; ++index) {
			if (particles[index].maxLife <= 0 || particles[index].life >= particles[index].maxLife)
				continue;
			++live;
			if (!states[index].valid)
				++invalid;
		}
		context->Unmap(crossProbeStaging->resource.get(), 0);
		if (invalid) {
			definition.crossArithmeticWarning = true;
			logger::warn(
				"[GPU Particles] Cross emitter '{}': diagnostic window has {} invalid auxiliary states among {} "
				"sampled live particles; rejected nonfinite arithmetic/invalid state, drawing skipped (not a "
				"whole-pool count)",
				definition.fileName, invalid, live);
		}
	} catch (const std::exception& error) {
		definition.crossArithmeticWarning = true;
		logger::warn("[GPU Particles] Cross optional diagnostic readback unavailable: {}", error.what());
	}
}

bool GPUParticles::PrepareCrossDraws()
{
	if (!UploadCrossSnapshot())
		return false;
	try {
		std::vector<std::pair<uint32_t, uint32_t>> plan;
		const auto addDraw = [&](uint32_t entries, uint32_t planes) {
			uint32_t instances;
			if (!GPUParticlesCross::CheckedInstances(entries, planes, instances))
				return;
			const auto key = std::pair{ entries, planes };
			if (std::find(plan.begin(), plan.end(), key) == plan.end())
				plan.push_back(key);
		};
		// Include individual transparent emitters as well: the pre-existing sort-unavailable
		// fallback can consume them additively. No upload is allowed after either loop starts.
		for (const auto& definition : emitters)
			if (definition.renderMode == RenderMode::CrossBillboard && definition.quota)
				addDraw(definition.quota, definition.cross.planeCount);
		for (const auto& group : renderGroups)
			if (group.hasCross)
				addDraw(group.totalEntries, group.planeBudget);
		const bool unchanged =
			plan.size() == crossDrawConstants.size() &&
			std::equal(plan.begin(), plan.end(), crossDrawConstants.begin(), [](const auto& key, const auto& cached) {
				return key.first == cached.entries && key.second == cached.planes && cached.buffer;
			});
		if (!unchanged) {
			std::vector<CrossDrawConstants> prepared;
			prepared.reserve(plan.size());
			for (const auto& [entries, planes] : plan) {
				auto buffer = eastl::make_unique<ConstantBuffer>(ConstantBufferDesc<GPUParticlesCross::UInt4>(),
					"GPUParticles::CrossDrawCB");
				buffer->Update(GPUParticlesCross::UInt4{ planes, entries, crossResourceGeneration, 0 });
				prepared.push_back({ entries, planes, std::move(buffer) });
			}
			crossDrawConstants = std::move(prepared);
		}
		return true;
	} catch (const std::exception& error) {
		crossAvailable = false;
		crossSnapshotValid = false;
		logger::error(
			"[GPU Particles] Cross draw preparation failed: {}; Cross disabled before group consumption; other shapes "
		    "retain their original sorted groups",
			error.what());
		return false;
	}
}

bool GPUParticles::BindCrossDraw(uint32_t entries, uint32_t planes, uint32_t& instances)
{
	if (!CrossReady())
		return false;
	if (!GPUParticlesCross::CheckedInstances(entries, planes, instances)) {
		static uint32_t reportedGeneration = 0;
		if (reportedGeneration != crossResourceGeneration) {
			reportedGeneration = crossResourceGeneration;
			logger::error(
				"[GPU Particles] Cross draw rejected: {} entries * {} actual planes exceeds InstanceCount "
				"representation",
				entries, planes);
		}
		return false;
	}
	const auto constants =
		std::find_if(crossDrawConstants.begin(), crossDrawConstants.end(), [&](const auto& prepared) {
			return prepared.entries == entries && prepared.planes == planes;
		});
	if (constants == crossDrawConstants.end() || !constants->buffer || !crossEmitterBuffer) {
		static uint32_t lastMissWarnFrame = UINT32_MAX;
		const uint32_t curFrame = globals::state ? globals::state->frameCount : 0u;
		if (lastMissWarnFrame == UINT32_MAX || curFrame - lastMissWarnFrame >= 300u) {
			lastMissWarnFrame = curFrame;
			logger::warn("[GPU Particles] BindCrossDraw missed constants for entries={} planes={} (cached={})",
				entries, planes, crossDrawConstants.size());
		}
		return false;
	}
	auto* context = globals::d3d::context;
	ID3D11Buffer* cb = constants->buffer->CB();
	context->VSSetConstantBuffers(2, 1, &cb);
	ID3D11ShaderResourceView* views[]{ crossEmitterBuffer->SRV(),
		crossStateBuffer ? crossStateBuffer->srv.get() : nullptr };
	context->VSSetShaderResources(4, 2, views);
	context->RSSetState(crossRasterizer.get());
	return true;
}
