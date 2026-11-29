#pragma once
// Included only by LightLimitFix.cpp, after the descriptor construction helpers.
#include "ParticleShadowRuntime.h"
#include "ParticleShadowProduction.h"
#include "ParticleShadowAtlasSnapshot.h"
#include "GPUParticles.h"
#include "Utils/D3D.h"
#include <atomic>
#include <cstring>

namespace ParticleShadowRuntime
{
	namespace
	{
		Diagnostics diagnostics;
		Diagnostics::Production pending;
		std::atomic<uint32_t> installedHooks{ 0 }, foreignObservations{ 0 };
		void Invalidated(const char* reason) noexcept { if (std::strcmp(pending.invalidation, "none") == 0) pending.invalidation = reason; }
		ParticleShadowProduction::Tracker production;
		ParticleShadowAtlas::Snapshot atlas;
		std::atomic<uint64_t> meshSnapshotBytes{0}, residentSnapshotBytes{0};
		void PublishSnapshotBudget() noexcept { meshSnapshotBytes.store(atlas.MeshBytes(),std::memory_order_release); residentSnapshotBytes.store(atlas.ResidentBytes(),std::memory_order_release); }
		bool AuthorizeMeshAtlas(void*,uint64_t resident,uint64_t candidate) noexcept { return globals::features::gpuParticles.AdmitMeshPointShadowSnapshot(resident,candidate); }
		winrt::com_ptr<ID3D11Texture2D> source;
		winrt::com_ptr<ID3D11ShaderResourceView> sourceView;
		D3D11_SHADER_RESOURCE_VIEW_DESC sourceDescription{};
		std::atomic<bool> collecting{ false }, foreignAccess{ false };
		std::atomic<DWORD> ownerThread{ 0 };
		thread_local RE::BSShadowLight* currentLight{};
		thread_local std::array<RE::BSShadowLight*, 32> lightStack{};
		thread_local uint32_t lightDepth{}, producerDepth{};
		struct Candidate
		{
			LightLimitFix::ParticleShadow record{};
			RE::NiPointer<RE::BSLight> light;
			bool frozen{};
			std::array<uint8_t, 7> padding{};
		};
		std::array<Candidate, LightLimitFix::MAX_LIGHTS> candidates;
		uint32_t candidateCount{}, frozenCount{};
		struct DepthMetadata
		{
			winrt::com_ptr<ID3D11DepthStencilView> view;
			winrt::com_ptr<ID3D11Resource> resource;
			D3D11_DEPTH_STENCIL_VIEW_DESC description{};
		};
		std::array<DepthMetadata, 64> depthCache;
		uint32_t depthCount{};

		bool Wanted()
		{
			return globals::features::lightLimitFix.loaded && globals::features::gpuParticles.NeedsPointShadows();
		}
		bool ObserveContext(ID3D11DeviceContext* context)
		{
			if (!collecting.load(std::memory_order_acquire) || context != globals::d3d::context) return false;
			if (ownerThread.load(std::memory_order_relaxed) != GetCurrentThreadId()) {
				foreignAccess.store(true, std::memory_order_release);
				foreignObservations.fetch_add(1, std::memory_order_relaxed);
				return false;
			}
			return production.Active();
		}
		DepthMetadata* DescribeDepth(ID3D11DepthStencilView* view)
		{
			if (!view) return nullptr;
			for (uint32_t i = 0; i < depthCount; ++i)
				if (depthCache[i].view.get() == view) return &depthCache[i];
			if (depthCount == depthCache.size()) { Invalidated("depth_cache_capacity"); production.Invalidate(); return nullptr; }
			auto& cached = depthCache[depthCount++];
			cached.view.copy_from(view);
			view->GetDesc(&cached.description);
			view->GetResource(cached.resource.put());
			return &cached;
		}
		void ObserveDepth(ID3D11DepthStencilView* view, bool clear, const D3D11_VIEWPORT* viewport)
		{
			auto* cached = DescribeDepth(view);
			if (!cached || cached->resource.get() != source.get()) return;
			const auto depth = ParticleShadowDiagnostics::DecodeDepthView(cached->description);
			if (clear) ++pending.targetClears;
			if (depth.dimension != D3D11_DSV_DIMENSION_TEXTURE2DARRAY) { Invalidated("depth_view_dimension"); production.Invalidate(); return; }
			D3D11_VIEWPORT empty{};
			const auto& port = viewport ? *viewport : empty;
			production.Observe(reinterpret_cast<uintptr_t>(currentLight), reinterpret_cast<uintptr_t>(source.get()),
				depth.mip, depth.firstSlice, depth.sliceCount, port.TopLeftX, port.TopLeftY, port.Width, port.Height,
				port.MinDepth, port.MaxDepth, clear);
		}
		void NameAtlas(ID3D11DeviceChild* resource, const char* name) noexcept
		{
			Util::SetResourceName(resource, "%s", name);
		}
	}

	void Begin() noexcept
	{
		struct PublishBudget { ~PublishBudget() { PublishSnapshotBudget(); } } publishBudget;
		atlas.Poll();
		globals::features::gpuParticles.InvalidateMeshPointShadowPublication(false);
		if (producerDepth++ != 0) {
			++pending.nesting; Invalidated("nested_producer");
			// A nested producer cannot publish an inner atlas while outer writes resume.
			collecting.store(false, std::memory_order_release);
			production.Invalidate(); atlas.Invalidate(); frozenCount = 0;
			foreignAccess.store(true, std::memory_order_release);
			return;
		}
		collecting.store(false, std::memory_order_release);
		foreignAccess.store(false, std::memory_order_relaxed);
		foreignObservations.store(0, std::memory_order_relaxed);
		pending = {}; pending.frame = globals::state->frameCount;
		ownerThread.store(GetCurrentThreadId(), std::memory_order_relaxed);
		if (globals::d3d::context && atlas.View()) {
			ID3D11ShaderResourceView* bound{}; globals::d3d::context->CSGetShaderResources(6, 1, &bound);
			if (bound == atlas.View()) {
				ID3D11ShaderResourceView* empty{}; globals::d3d::context->CSSetShaderResources(6, 1, &empty);
			}
			if (bound) bound->Release();
		}
		atlas.Invalidate(); frozenCount = 0;
		for (uint32_t i = 0; i < candidateCount; ++i) candidates[i] = {};
		candidateCount = 0;
		for (uint32_t i = 0; i < depthCount; ++i) depthCache[i] = {};
		depthCount = 0;
		source = nullptr; sourceView = nullptr; sourceDescription = {};
		globals::features::lightLimitFix.particleSnapshot.publication.complete = false;
		production.Begin(globals::state->frameCount, 0, 0, 0, 0, false);
		struct PublishBegin { ~PublishBegin() { pending.epoch = production.Epoch(); diagnostics.begin = { pending.frame, pending.epoch, pending.beginReason }; } } publish;
		try {
			if (!Wanted()) { pending.beginReason = "not_wanted"; atlas.Reset(); return; }
			if (!globals::game::renderer) { pending.beginReason = "renderer_missing"; atlas.Reset(); return; }
			if (!globals::d3d::context) { pending.beginReason = "context_missing"; atlas.Reset(); return; }
			if (!globals::d3d::device) { pending.beginReason = "device_missing"; atlas.Reset(); return; }
			auto* view = ParticleLightDetail::ShadowView();
			uintptr_t key{}; uint32_t first{}, count{}, width{}, height{};
			ParticleShadowDiagnostics::Sample sourceSample;
			ParticleLightDetail::ShadowMetadata metadata;
			const bool described = ParticleLightDetail::DescribeShadow(view, key, first, count, &width, &height, &sourceSample, ParticleLightDetail::DiagnosticMode::ReuseMetadata, &metadata);
			pending.texture = metadata.texture; pending.view = metadata.view;
			if (!described) { pending.beginReason = ParticleShadowDiagnostics::Name(sourceSample.reason); return; }
			winrt::com_ptr<ID3D11Resource> resource; view->GetResource(resource.put());
			if (!resource || FAILED(resource->QueryInterface(__uuidof(ID3D11Texture2D), source.put_void()))) { pending.beginReason = "source_not_texture"; return; }
			D3D11_TEXTURE2D_DESC description{}; source->GetDesc(&description);
			pending.texture = description;
			sourceDescription = metadata.view;
			const auto plan = ParticleLighting::DescribeDepthSnapshot(description, sourceDescription);
			if (!plan.accepted) { pending.beginReason = plan.reason; return; }
			sourceView.copy_from(view); view->GetDesc(&sourceDescription); pending.view = sourceDescription;
			production.Begin(globals::state->frameCount, key, width, height, description.ArraySize, true);
			collecting.store(production.Active(), std::memory_order_release);
			pending.beginReason = production.Active() ? "collecting" : "tracker_inactive";
		} catch (...) { pending.beginReason = "exception"; production.Invalidate(); atlas.Invalidate(); }
	}

	void End() noexcept
	{
		if (producerDepth) --producerDepth;
		if (!producerDepth) collecting.store(false, std::memory_order_release);
	}

	void EnterLight(RE::BSShadowLight* light) noexcept
	{
		if (lightDepth < lightStack.size()) lightStack[lightDepth] = currentLight;
		++lightDepth;
		currentLight = light;
		if (!ObserveContext(globals::d3d::context)) return;
		if (lightDepth > lightStack.size()) { Invalidated("light_stack_capacity"); production.Invalidate(); return; }
		try {
			if (!light || light->GetIsDirectionalLight()) return;
			for (uint32_t i = 0; i < candidateCount; ++i) if (candidates[i].light.get() == light) return;
			if (candidateCount == candidates.size()) { Invalidated("candidate_capacity"); production.Invalidate(); return; }
			candidates[candidateCount++].light.reset(light); ++pending.candidates;
		} catch (...) { Invalidated("light_exception"); production.Invalidate(); }
	}
	void ExitLight(RE::BSShadowLight*) noexcept
	{
		if (!lightDepth) { currentLight = nullptr; return; }
		--lightDepth;
		currentLight = lightDepth < lightStack.size() ? lightStack[lightDepth] : nullptr;
	}

	void BeforeDraw(ID3D11DeviceContext* context) noexcept
	{
		if (!ObserveContext(context)) return;
		++pending.draws;
		try {
			winrt::com_ptr<ID3D11DepthStencilView> view;
			context->OMGetRenderTargets(0, nullptr, view.put());
			if (!view) return;
			auto* cached = DescribeDepth(view.get());
			if (!cached || cached->resource.get() != source.get()) return;
			++pending.targetDraws;
			D3D11_VIEWPORT ports[D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE]{};
			UINT count = static_cast<UINT>(std::size(ports)); context->RSGetViewports(&count, ports);
			if (count != 1) { Invalidated("viewport_count"); production.Invalidate(); return; }
			ObserveDepth(view.get(), false, ports);
		} catch (...) { Invalidated("draw_exception"); production.Invalidate(); }
	}
	void BeforeClear(ID3D11DeviceContext* context, ID3D11DepthStencilView* view, unsigned flags) noexcept
	{
		if (!ObserveContext(context) || !(flags & D3D11_CLEAR_DEPTH)) return;
		++pending.clears;
		try { ObserveDepth(view, true, nullptr); } catch (...) { Invalidated("clear_exception"); production.Invalidate(); }
	}
	void BeforeWrite(ID3D11DeviceContext* context, ID3D11Resource* destination) noexcept
	{
		if (ObserveContext(context) && destination == source.get()) { ++pending.writes; Invalidated("source_write"); production.Invalidate(); }
	}
	void UnknownCommands(ID3D11DeviceContext* context) noexcept
	{
		if (ObserveContext(context)) { ++pending.unknownCommands; Invalidated("unknown_commands"); production.Invalidate(); }
	}

	void Freeze() noexcept
	{
		// Only the matching ProductionScope may consume producerDepth.
		collecting.store(false, std::memory_order_release);
		struct PublishProduction { ~PublishProduction() { pending.foreign = foreignObservations.load(std::memory_order_relaxed); pending.frozen = frozenCount; diagnostics.production = pending; PublishSnapshotBudget(); } } publish;
		try {
			const char* gate = nullptr;
			if (ownerThread.load(std::memory_order_relaxed) != GetCurrentThreadId()) gate = "owner_thread_mismatch";
			else if (foreignAccess.load(std::memory_order_acquire)) gate = "foreign_or_nested_access";
			else if (!Wanted()) gate = "not_wanted";
			else if (!source) gate = "source_missing";
			else if (!sourceView) gate = "source_view_missing";
			else if (production.Frame() != globals::state->frameCount) gate = "frame_changed";
			if (gate) { pending.reason = gate; production.Invalidate(); return; }
			production.Seal();
			if (!production.Ready(globals::state->frameCount, production.Epoch())) { pending.reason = "tracker_not_ready"; return; }
			const uint32_t first = sourceDescription.Texture2DArray.FirstArraySlice;
			const uint32_t count = sourceDescription.Texture2DArray.ArraySize;
			// Both metadata construction and actual DSV ownership refer to the retained source.
			uintptr_t currentKey{}; uint32_t currentFirst{}, currentCount{};
			ParticleShadowDiagnostics::Sample sourceSample;
			if (!ParticleLightDetail::DescribeShadow(ParticleLightDetail::ShadowView(), currentKey, currentFirst, currentCount, nullptr, nullptr, &sourceSample, ParticleLightDetail::DiagnosticMode::ReuseMetadata)) { pending.reason = ParticleShadowDiagnostics::Name(sourceSample.reason); return; }
			if (currentKey != reinterpret_cast<uintptr_t>(source.get()) || currentFirst != first || currentCount != count) { pending.reason = "source_changed"; return; }
			pending.makeShadow.Begin(globals::state->frameCount);
			for (uint32_t i = 0; i < candidateCount; ++i) {
				auto& candidate = candidates[i];
				const auto* proof = production.Find(reinterpret_cast<uintptr_t>(candidate.light.get()));
				if (!proof) { ++pending.proofMissing; continue; }
				if (!proof->valid) { ++pending.proofInvalid; continue; }
				auto* light = static_cast<RE::BSShadowLight*>(candidate.light.get());
				std::array<int32_t, 8> ports{}; std::array<float, 32> transforms{};
				ParticleShadowDiagnostics::Sample rejection;
				++pending.makeShadow.candidates;
				candidate.frozen = REL::Module::IsVR() ?
					ParticleLightDetail::MakeShadow(light, light->GetVRRuntimeData(), first, count, candidate.record, ports, transforms, &rejection, proof->slice, proof->coverage, ParticleLightDetail::DiagnosticMode::ReuseMetadata) :
					ParticleLightDetail::MakeShadow(light, light->GetRuntimeData(), first, count, candidate.record, ports, transforms, &rejection, proof->slice, proof->coverage, ParticleLightDetail::DiagnosticMode::ReuseMetadata);
				if (candidate.frozen) ++pending.makeShadow.accepted;
				else pending.makeShadow.Reject(rejection);
				frozenCount += candidate.frozen;
			}
			if (!frozenCount) { pending.reason = candidateCount ? "no_frozen_records" : "no_candidates"; return; }
			// This private SRV is only consumed in CS t6, guarded/restored by the point pass.
			// Drop any leaked binding/reference before a potential budget-limited rebuild.
			ID3D11ShaderResourceView* previous{}; globals::d3d::context->CSGetShaderResources(6, 1, &previous);
			if (previous == atlas.View() && previous) {
				ID3D11ShaderResourceView* empty{}; globals::d3d::context->CSSetShaderResources(6, 1, &empty);
			}
			if (previous) previous->Release();
			ParticleShadowAtlas::CaptureBudget budget;
			budget.meshOnly = !globals::features::gpuParticles.NeedsLegacyPointShadows();
			budget.authorize = AuthorizeMeshAtlas;
			if (!atlas.Capture(globals::d3d::device, globals::d3d::context, source.get(), sourceDescription,
				globals::state->frameCount, production.Epoch(), NameAtlas, budget)) {
				frozenCount = 0; pending.reason = "atlas_capture_failed";
				globals::features::gpuParticles.InvalidateMeshPointShadowPublication(true);
			}
			else pending.reason = "captured";
			pending.atlasReason = atlas.LastReason(); pending.atlasResult = atlas.LastResult();
		} catch (...) { pending.reason = "exception"; atlas.Invalidate(); frozenCount = 0; globals::features::gpuParticles.InvalidateMeshPointShadowPublication(true); }
	}
	Diagnostics GetDiagnostics() noexcept { auto result = diagnostics; result.hookMask = installedHooks.load(std::memory_order_acquire); return result; }
	void PublishHookMask(uint32_t mask) noexcept { installedHooks.store(mask, std::memory_order_release); }
	uint64_t Epoch() noexcept { return production.Epoch(); }
	uint64_t SnapshotBytes() noexcept { return atlas.Bytes(); }
	uint64_t MeshSnapshotBytes() noexcept { return meshSnapshotBytes.load(std::memory_order_acquire); }
	uint64_t SnapshotResidentBytes() noexcept { return residentSnapshotBytes.load(std::memory_order_acquire); }
	void PollSnapshotRetirement() noexcept { atlas.Poll(); PublishSnapshotBudget(); }
	uint32_t FrozenCount() noexcept { return atlas.Ready(globals::state->frameCount, production.Epoch()) ? frozenCount : 0; }
}

void LightLimitFix::GetFrozenParticleShadows(std::vector<ParticleShadow>& records, ID3D11ShaderResourceView*& view) const
{
	using namespace ParticleShadowRuntime;
	using namespace ParticleShadowDiagnostics;
	records.assign(particleSnapshot.lights.size(), {}); view = nullptr;
	auto& phase = particleShadowDiagnostics.consume;
	++particleShadowDiagnostics.consumeCalls; phase.Begin(globals::state->frameCount);
	auto& consume = diagnostics.consume;
	consume = {}; consume.frame = globals::state->frameCount; consume.epoch = production.Epoch(); consume.publicationEpoch = particleSnapshot.shadowEpoch;
	if (!Wanted()) { consume.reason = "not_wanted"; return; }
	if (!particleSnapshot.publication.Ready(globals::state->frameCount, MAX_LIGHTS)) { consume.reason = "publication_not_ready"; return; }
	if (particleSnapshot.shadowEpoch != production.Epoch()) { consume.reason = "epoch_mismatch"; return; }
	if (!production.Ready(globals::state->frameCount, particleSnapshot.shadowEpoch)) { consume.reason = "production_not_ready"; return; }
	if (!atlas.Ready(globals::state->frameCount, particleSnapshot.shadowEpoch)) { consume.reason = "atlas_not_ready"; return; }
	if (FAILED(globals::d3d::device->GetDeviceRemovedReason())) { consume.reason = "device_removed"; return; }
	consume.reason = "no_matching_frozen_records";
	for (size_t i = 0; i < records.size() && i < particleSnapshot.identities.size(); ++i) {
		auto* identity = particleSnapshot.identities[i].get();
		if (!identity || !identity->IsShadowLight()) continue;
		++phase.candidates; ++consume.candidates;
		RecordWriteLight(globals::state->frameCount, WriteKind::Consume, reinterpret_cast<uintptr_t>(identity));
		for (uint32_t j = 0; j < candidateCount; ++j) {
			if (candidates[j].light.get() != identity || !candidates[j].frozen) continue;
			records[i] = candidates[j].record; ++phase.accepted; ++consume.accepted; consume.reason = "accepted"; view = atlas.View(); break;
		}
	}
}
