#pragma once
// Included only in GPUParticles.cpp after Mesh runtime definitions.
#include "GPUParticlesSunShadow.h"
#include "GPUParticlesSunShadowDraw.h"
#include "GPUParticlesSunShadowCapture.h"
#include "RE/B/BSShadowDirectionalLight.h"

namespace GPUParticlesSunShadow
{
	struct Runtime
	{
		struct Receipt
		{
			uint32_t frame{}, cascades{}, matched{}, cleared{}, submitted{}, draws{}, width{}, height{}, mip{}, slice{};
			uint32_t directlyBound{};
			bool maskObserved{};
		};
		struct Rasterizer
		{
			D3D11_RASTERIZER_DESC description{};
			ComPtr<ID3D11RasterizerState> state;
		};

		ComPtr<ID3D11VertexShader> vertex;
		ComPtr<ID3D11Buffer> emitter, projection, control;
		std::array<Rasterizer, 12> rasterizers;
		std::vector<Packet> packets;
		std::array<std::vector<uint8_t>, 3> submittedPackets;
		std::array<DepthView, 3> writtenViews; // only held for the open diagnostics panel
		Views views{};
		Receipt receipt;
		Capture capture;
		uint64_t particleGeneration{}, meshGeneration{}, mainGeneration{};
		uint32_t tick{};
		bool attempted{}, ready{}, diagnose{};

		bool PrepareDevice(ID3D11Device* device)
		{
			if (attempted) return vertex && emitter && projection && control;
			attempted = true;
			vertex.Attach(static_cast<ID3D11VertexShader*>(Util::CompileShader(L"Data\\Shaders\\GPUParticles\\MeshSunShadowVS.hlsl", {}, "vs_5_0")));
			if (!vertex) return false;
			Util::SetResourceName(vertex.Get(), "GPUParticles::MeshSunShadowVS");
			const auto make = [device](auto& buffer, UINT bytes, const char* name) {
				D3D11_BUFFER_DESC desc{};
				desc.ByteWidth = bytes; desc.Usage = D3D11_USAGE_DYNAMIC;
				desc.BindFlags = D3D11_BIND_CONSTANT_BUFFER; desc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
				if (FAILED(device->CreateBuffer(&desc, nullptr, &buffer))) return false;
				Util::SetResourceName(buffer.Get(), "%s", name);
				return true;
			};
			return make(emitter, sizeof(Packet::emitter), "GPUParticles::MeshSunEmitter") &&
				make(projection, sizeof(Projection), "GPUParticles::MeshSunProjection") &&
				make(control, sizeof(DrawControl), "GPUParticles::MeshSunDrawControl");
		}

		ID3D11RasterizerState* TwoSided(ID3D11RasterizerState* native) noexcept
		{
			D3D11_RASTERIZER_DESC desc{};
			if (native) native->GetDesc(&desc);
			else desc = CD3D11_RASTERIZER_DESC(D3D11_DEFAULT);
			if (native && desc.CullMode == D3D11_CULL_NONE && desc.FillMode == D3D11_FILL_SOLID && !desc.ScissorEnable) return native;
			desc.CullMode = D3D11_CULL_NONE;
			desc.FillMode = D3D11_FILL_SOLID;
			// The single-slice cascade owns the observed viewport. Do not inherit a
			// smaller per-object scissor; the native scissors themselves stay untouched.
			desc.ScissorEnable = FALSE;
			for (auto& row : rasterizers) {
				if (row.state && std::memcmp(&row.description, &desc, sizeof(desc)) == 0) return row.state.Get();
				if (row.state) continue;
				if (FAILED(globals::d3d::device->CreateRasterizerState(&desc, &row.state))) return nullptr;
				row.description = desc;
				Util::SetResourceName(row.state.Get(), "GPUParticles::MeshSunRasterizer");
				return row.state.Get();
			}
			return nullptr;
		}
	};

	namespace
	{
		using DepthTarget = RE::RENDER_TARGETS_DEPTHSTENCIL;
		std::atomic<bool> hooksInstalled{ false };
		struct Window
		{
			std::shared_ptr<Runtime> frame;
			RE::BSShadowDirectionalLight* sun{};
			ID3D11DeviceContext* context{};
			Clears clears;
			struct Progress
			{
				DepthView target;
				uint32_t clear{}, attempts{}, packets{};
				bool nearClamp{};
			};
			std::array<Progress, 3> progress{};
			uint32_t fastRevision{}, fastTarget{ UINT(-1) }, fastSlot{ UINT(-1) };
			uint32_t mainDepth{}, cascadeDepth{};
			bool blocked{}, drawing{};
		};
		thread_local Window window;

		RE::BSShadowDirectionalLight* CurrentSun() noexcept
		{
			auto* manager = globals::game::smState;
			auto* scene = manager ? manager->shadowSceneNode[0] : nullptr;
			return scene ? scene->GetRuntimeData().sunShadowDirLight : nullptr;
		}
		bool Observing(ID3D11DeviceContext* context) noexcept
		{
			return window.frame && !window.blocked && !window.drawing && context == window.context &&
				globals::state && window.frame->receipt.frame == globals::state->frameCount;
		}
		bool ShadowTarget(uint32_t id) noexcept
		{
			return id == DepthTarget::kSHADOWMAPS || id == DepthTarget::kSHADOWMAPS_ESRAM || id == DepthTarget::kVOLUMETRIC_LIGHTING_SHADOWMAPS_ESRAM;
		}
	}

	void SetHooksInstalled(bool installed) noexcept { hooksInstalled.store(installed, std::memory_order_release); }

	MainScope::MainScope() noexcept
	{
		if (window.mainDepth++ != 0) { window.blocked = true; return; }
		if (!hooksInstalled.load(std::memory_order_acquire) || REL::Module::IsVR() || !globals::d3d::context) return;
		auto* sun = CurrentSun();
		if (!sun) return;
		if (auto frame = globals::features::gpuParticles.PrepareMeshSunShadowFrame()) {
			window.frame = std::move(frame);
			window.sun = sun;
			window.context = globals::d3d::context;
		}
	}
	MainScope::~MainScope()
	{
		if (--window.mainDepth != 0) return;
		if (window.frame) {
			window.frame->views = {};
			window.frame->ready = false;
			window = {};
		} else window.blocked = false;
	}

	CascadeScope::CascadeScope(RE::BSShadowDirectionalLight* light) noexcept
	{
		if (!window.frame || !light || light != window.sun || window.blocked) return;
		entered = true;
		if (window.cascadeDepth++ != 0) { window.blocked = true; return; }
		++window.frame->receipt.cascades;
	}
	CascadeScope::~CascadeScope() { if (entered) --window.cascadeDepth; }

	void ObserveClear(ID3D11DeviceContext* context, ID3D11DepthStencilView* view, UINT flags, float depth) noexcept
	{
		if (Observing(context)) window.clears.Observe(view, flags, depth);
	}
	void ObserveWrite(ID3D11DeviceContext* context, ID3D11Resource* destination, UINT subresource) noexcept
	{
		if (Observing(context)) window.clears.Overwrite(destination, subresource);
	}
	void ObserveViewWrite(ID3D11DeviceContext* context, ID3D11View* view) noexcept
	{
		if (!Observing(context) || !view) return;
		ComPtr<ID3D11Resource> resource;
		view->GetResource(&resource);
		if (resource) window.clears.Overwrite(resource.Get(), UINT(-1));
	}
	static void TrySubmit(ID3D11DeviceContext* context, bool nativeDraw, ID3D11Resource* copiedSource = nullptr, UINT copiedSubresource = UINT(-1)) noexcept
	{
		if (!Observing(context) || window.cascadeDepth != 1 || !globals::game::shadowState || !globals::game::renderer) return;
		auto& gameState = globals::game::shadowState->GetRuntimeData();
		const uint32_t target = gameState.depthStencil, slot = gameState.depthStencilSlice;
		if (!ShadowTarget(target) || (target == window.fastTarget && slot == window.fastSlot && window.clears.Revision() == window.fastRevision)) return;

		auto* state = globals::state;
		using Utility = SIE::ShaderCache::UtilityShaderFlags;
		const auto technique = state->modifiedVertexDescriptor;
		const bool utilityDepth = nativeDraw && state->currentShader && state->currentShader->shaderType.get() == RE::BSShader::Type::Utility &&
			(technique & static_cast<uint32_t>(Utility::RenderShadowmap)) && !(technique & static_cast<uint32_t>(Utility::RenderShadowmapPb));
		// Scope and DSV identify the producer even if this cascade has no Utility draw.
		// Use the engine target/view table only to corroborate the currently bound DSV.
		const auto& entry = globals::game::renderer->GetDepthStencilData().depthStencils[target];
		if (!entry.texture || slot >= std::size(entry.views) || !entry.views[slot]) return;
		ComPtr<ID3D11DepthStencilView> view;
		context->OMGetRenderTargets(0, nullptr, &view);
		if (view.Get() != entry.views[slot]) return;
		auto depth = Describe(view.Get());
		if (depth.resource.Get() != entry.texture || depth.slices != 1) return;
		if (CurrentSun() != window.sun) { window.blocked = true; return; }

		const auto& descriptors = window.sun->GetRuntimeData().shadowmapDescriptors;
		const auto count = descriptors.size();
		if (count == 0 || count > window.progress.size()) return;
		uint32_t cascade = count;
		for (uint32_t index = 0; index < count; ++index) {
			const auto& descriptor = descriptors[index];
			if (static_cast<uint32_t>(descriptor.renderTarget) != target || descriptor.shadowmapIndex >= std::size(entry.views) ||
				entry.views[descriptor.shadowmapIndex] != view.Get()) continue;
			if (cascade != count) return; // ambiguous view identity
			cascade = index;
		}
		if (cascade == count) return;
		auto& frame = *window.frame;
		const auto rememberTarget = [&] {
			window.fastRevision = window.clears.Revision(); window.fastTarget = target; window.fastSlot = slot;
		};
		frame.receipt.matched |= 1u << cascade;
		const auto cleared = window.clears.Fresh(depth);
		if (!cleared) { rememberTarget(); return; }
		frame.receipt.cleared |= 1u << cascade;
		auto& progress = window.progress[cascade];
		auto& submitted = frame.submittedPackets[cascade];
		if (progress.clear != cleared || !progress.target.Covers(depth)) {
			progress = { depth, cleared };
			std::fill(submitted.begin(), submitted.end(), uint8_t{0});
		}
		// Do not infer a clamp permutation from whichever shader was last bound
		// at a copy or empty-cascade boundary. Only a real draw in this view proves it.
		if (utilityDepth) progress.nearClamp = (technique & static_cast<uint32_t>(Utility::RenderShadowmapClamped)) != 0;
		if (progress.attempts >= 2 || progress.packets == frame.packets.size()) { rememberTarget(); return; }
		if (!globals::features::gpuParticles.MeshSunShadowFrameCurrent(frame)) { window.blocked = true; return; }
		D3D11_TEXTURE2D_DESC texture{};
		entry.texture->GetDesc(&texture);
		if (texture.SampleDesc.Count != 1 || depth.mip >= texture.MipLevels || depth.firstSlice >= texture.ArraySize) return;
		if (copiedSource && (copiedSource != depth.resource.Get() || (copiedSubresource != UINT(-1) &&
			copiedSubresource != D3D11CalcSubresource(depth.mip, depth.firstSlice, texture.MipLevels)))) return;
		const UINT width = std::max(1u, texture.Width >> depth.mip), height = std::max(1u, texture.Height >> depth.mip);
		D3D11_VIEWPORT port{};
		UINT ports = 0;
		context->RSGetViewports(&ports, nullptr);
		if (ports != 1) return;
		context->RSGetViewports(&ports, &port);

		ComPtr<ID3D11Buffer> vsPerFrame;
		context->VSGetConstantBuffers(12, 1, &vsPerFrame);
		if (!vsPerFrame) return;
		D3D11_BUFFER_DESC frameDesc{};
		vsPerFrame->GetDesc(&frameDesc);
		if (frameDesc.ByteWidth < 656) return;

		DirectX::XMFLOAT4X4 fromWorld;
		std::memcpy(&fromWorld, &descriptors[cascade].lightTransform, sizeof(fromWorld));
		Projection projection{};
		if (!MakeProjection(fromWorld, width, height, port, progress.nearClamp, projection)) {
			// descriptors[cascade].lightTransform may not be finalized during RenderCascade;
			// MeshSunShadowVS projects via the already-bound cascade VS b12 (PerFrame).
			projection.fromWorld = { 1,0,0,0, 0,1,0,0, 0,0,1,0, 0,0,0,1 };
			projection.xyToClip = { 1, 1, 0, 0 };
			projection.depthToClip = { 1, 0, progress.nearClamp ? 1.f : 0.f, 0.f };
		}
		if (!DepthPipeline(context)) return;
		ComPtr<ID3D11RasterizerState> raster;
		context->RSGetState(&raster);
		auto* twoSided = frame.TwoSided(raster.Get());
		if (!twoSided) return;
		// Suppress reentrancy while drawing. Retry only unsent packets once, e.g. if a Map failed.
		struct Submission { Submission() { window.drawing = true; } ~Submission() { window.drawing = false; } } submitting;
		TracyD3D11Zone(globals::state->tracyCtx, "GPUParticles::MeshSunShadow");
		++progress.attempts;
		const UINT srcSubresource = D3D11CalcSubresource(depth.mip, depth.firstSlice, texture.MipLevels);
		DXGI_FORMAT srvFormat = DXGI_FORMAT_UNKNOWN;
		if (entry.depthSRV) {
			D3D11_SHADER_RESOURCE_VIEW_DESC srvDesc{};
			entry.depthSRV->GetDesc(&srvDesc);
			srvFormat = srvDesc.Format;
		}
		const bool capturingCascade = frame.capture.ShouldCaptureCascade(frame.receipt.frame, cascade);
		if (capturingCascade) {
			frame.capture.BeginProducerCascade(globals::d3d::device, context, frame.receipt.frame, cascade,
				depth.resource.Get(), srcSubresource, width, height, depth.mip, depth.firstSlice,
				texture.Format, srvFormat, port, progress.nearClamp, projection, frame.packets.front(),
				frame.views, raster.Get(), twoSided);
		}
		const auto draws = Draw(context, { frame.vertex.Get(), frame.emitter.Get(), frame.projection.Get(), frame.control.Get() },
			frame.views, projection, frame.packets, raster.Get(), twoSided, submitted);
		if (capturingCascade) {
			frame.capture.EndProducerCascade(context, draws);
		}
		progress.packets += draws;
		if (progress.packets == frame.packets.size() || progress.attempts >= 2) rememberTarget();
		if (draws) {
			if (frame.diagnose) frame.writtenViews[cascade] = depth;
			frame.receipt.submitted |= 1u << cascade;
			frame.receipt.draws += draws;
			frame.receipt.width = width; frame.receipt.height = height;
			frame.receipt.mip = depth.mip; frame.receipt.slice = depth.firstSlice;
		}
	}
	void CascadeScope::Finish() noexcept
	{
		// An empty batch may still have the actual, freshly cleared cascade bound.
		if (entered && window.cascadeDepth == 1) TrySubmit(window.context, false);
	}
	void BeforeDraw(ID3D11DeviceContext* context) noexcept { TrySubmit(context, true); }
	void BeforeCopy(ID3D11DeviceContext* context, ID3D11Resource* source, UINT subresource) noexcept
	{
		if (!source || !Observing(context)) return;
		TrySubmit(context, false, source, subresource);
		TrySubmit(context, false, source, subresource); // use any remaining retry before the native read
		// A read seals this clear lease even when no packet was admitted, so a later
		// Finish cannot paint a source that an earlier destination already missed.
		window.clears.Overwrite(source, subresource);
	}
}

std::shared_ptr<GPUParticlesSunShadow::Runtime> GPUParticles::PrepareMeshSunShadowFrame() noexcept
{
	using namespace GPUParticlesSunShadow;
	using GPUParticlesShadows::Classify, GPUParticlesShadows::Route;
	const auto wants = [](const auto& definition) {
		return Classify(definition.castShadows, definition.volume, definition.renderMode == RenderMode::Mesh,
			definition.blendMode == BlendMode::Opaque) == Route::NativeSunDepth;
	};
	if (!loaded || !settings.Enabled || !globals::shaderCache || !globals::shaderCache->IsEnabled() || !globals::state ||
		!globals::d3d::device || globals::state->IsFullScreenMenuOpen() || Util::IsInterior() ||
		(globals::game::sky && globals::game::sky->flags.any(RE::Sky::Flags::kHideSky)) ||
		std::none_of(emitters.begin(), emitters.end(), wants)) return {};
	try {
		// Core simulation/update stays under its original single-attempt gate. Only the
		// caster needs it before native maps; other Early consumers still run after them.
		EnsureUpdatedForFrame(GPUParticlesFrame::Phase::Early);
		if (!meshSunShadow) meshSunShadow = std::make_shared<Runtime>();
		auto& result = *meshSunShadow;
		result.ready = false; result.views = {}; result.packets.clear(); result.receipt = {};
		result.writtenViews = {}; result.diagnose = updatePanelVisible;
		result.receipt.frame = globals::state->frameCount;
		FrameState core;
		if (!QueryFrameState(result.receipt.frame, true, core) || !meshRuntime) return {};
		const auto& mesh = *meshRuntime;
		if (!mesh.vertices || !mesh.triangles || !mesh.states || !mesh.draws) return {};
		static_assert(sizeof(EmitterData) == sizeof(Packet::emitter));
		for (uint32_t index = 0; index < emitters.size(); ++index) {
			const auto& definition = emitters[index];
			if (!wants(definition) || !MeshReady(index) || index >= mesh.drawRows.size() || index >= mesh.frameMetadata.size()) continue;
			const auto& row = mesh.drawRows[index];
			const uint64_t instances = uint64_t{ definition.quota } * row.y;
			if (row.w != 1 || !instances || instances > mesh.limits.trianglesPerGroup || instances > GPUParticlesMesh::Geometry::MaximumBufferElements) continue;
			const auto data = BuildEmitterData(definition, definition.previousWorldPosition, index, definition.slotBase, 0);
			const auto& pub = mesh.frameMetadata[index].publication;
			auto& packet = result.packets.emplace_back();
			std::memcpy(packet.emitter.data(), &data, sizeof(data));
			packet.draw.publication = { pub.x, pub.y, pub.z, pub.w };
			packet.draw.control = { static_cast<uint32_t>(instances), 0, 0, 0 };
		}
		if (result.packets.empty() || !result.PrepareDevice(globals::d3d::device)) return {};
		for (auto& submitted : result.submittedPackets) submitted.resize(result.packets.size());
		result.views = { core.particles.get(), mesh.vertices->srv.get(), mesh.triangles->srv.get(), mesh.states->MetaSRV(), mesh.states->StateSRV(), mesh.draws->srv.get(), InstancePoseSRV() };
		result.particleGeneration = core.generation; result.meshGeneration = mesh.generation; result.mainGeneration = meshMainGeneration;
		result.tick = updateTiming.frameIndex; result.ready = true;
		return meshSunShadow;
	} catch (...) { return {}; }
}

bool GPUParticles::MeshSunShadowFrameCurrent(const GPUParticlesSunShadow::Runtime& frame) const
{
	FrameState current;
	return meshSunShadow.get() == &frame && frame.ready && meshRuntime && meshRuntime->committed && meshRuntime->states &&
		QueryFrameState(frame.receipt.frame, true, current) && current.generation == frame.particleGeneration &&
		current.particles.get() == frame.views[0] && meshMainGeneration == frame.mainGeneration &&
		meshRuntime->mainGeneration == frame.mainGeneration && meshRuntime->generation == frame.meshGeneration &&
		meshRuntime->frame == current.frame && updateTiming.frameIndex == frame.tick && meshRuntime->states->Ready(meshMainGeneration, frame.tick);
}

void GPUParticles::RetireMeshSunShadowDiagnostics() noexcept
{
	if (!meshSunShadow || !meshSunShadow->diagnose) return;
	meshSunShadow->writtenViews = {};
	meshSunShadow->diagnose = false;
}

void GPUParticles::InvalidateMeshSunShadowCapture(const char* why) noexcept
{
	if (meshSunShadow) meshSunShadow->capture.Invalidate(why);
}

void GPUParticles::ObserveMeshSunShadowSource() noexcept
{
	if (!meshSunShadow || !meshSunShadow->diagnose || !globals::state || !globals::d3d::context) return;
	auto& frame = *meshSunShadow;
	if (frame.receipt.frame != globals::state->frameCount || !frame.receipt.submitted) return;
	// The dirty-state callback sees the Utility bindings before the native mask draw.
	// A zero match can be a native copy and is not proof that sampling failed.
	std::array<ID3D11ShaderResourceView*, 2> sources{};
	globals::d3d::context->PSGetShaderResources(3, static_cast<UINT>(sources.size()), sources.data());
	frame.receipt.maskObserved = true;
	for (auto* raw : sources) {
		GPUParticlesSunShadow::ComPtr<ID3D11ShaderResourceView> source;
		source.Attach(raw);
		if (!source) continue;
		D3D11_SHADER_RESOURCE_VIEW_DESC desc{};
		source->GetDesc(&desc);
		if (desc.ViewDimension != D3D11_SRV_DIMENSION_TEXTURE2DARRAY) continue;
		GPUParticlesSunShadow::ComPtr<ID3D11Resource> resource;
		source->GetResource(&resource);
		const auto& view = desc.Texture2DArray;
		for (uint32_t cascade = 0; cascade < frame.writtenViews.size(); ++cascade) {
			const auto& depth = frame.writtenViews[cascade];
			if (cascade < view.ArraySize && depth.resource.Get() == resource.Get() && view.MostDetailedMip == depth.mip &&
				depth.firstSlice >= view.FirstArraySlice && depth.firstSlice - view.FirstArraySlice == cascade)
				frame.receipt.directlyBound |= 1u << cascade;
		}
	}
}

void GPUParticles::RunMeshSunShadowProducerAudit() noexcept
{
	if (!meshSunShadow || !globals::state || !globals::d3d::context) return;
	const uint32_t frame = globals::state->frameCount;
	if (!meshSunShadow->capture.InFlight() || meshSunShadow->capture.CaptureFrame() != frame) return;
	Deferred::ShadowMatrixSnapshot snapshot;
	const DirectX::XMFLOAT4X4* postProj = nullptr;
	const uint32_t cascade = meshSunShadow->capture.Producer().cascade;
	if (cascade < 2 && Deferred::GetSingleton() && Deferred::GetSingleton()->QueryShadowMatrices(frame, snapshot))
		postProj = &snapshot.data.ShadowProj[cascade];
	meshSunShadow->capture.RunProducerAudit(globals::d3d::context, frame, postProj);
}

void GPUParticles::ObserveMeshSunShadowUtilityBeforeDraw(ID3D11DeviceContext* context, uint32_t srvSlot,
	ID3D11ShaderResourceView* mainShadowSRV, ID3D11ShaderResourceView* sceneDepthSRV,
	ID3D11Buffer* b0, ID3D11Buffer* b2, ID3D11Buffer* b12) noexcept
{
	if (!meshSunShadow || !globals::state || !context) return;
	uint32_t maskW = 0, maskH = 0;
	if (auto* renderer = globals::game::renderer) {
		const auto& rt = renderer->GetRuntimeData().renderTargets[RE::RENDER_TARGETS::kSHADOW_MASK];
		if (rt.texture) {
			D3D11_TEXTURE2D_DESC td{};
			rt.texture->GetDesc(&td);
			maskW = td.Width; maskH = td.Height;
		}
	}
	meshSunShadow->capture.BeforeUtilityDraw(context, globals::state->frameCount, srvSlot, mainShadowSRV, sceneDepthSRV,
		b0, b2, b12, shadowAnchorDiagnostics.enabled && shadowAnchorDiagnostics.captured,
		{ shadowAnchorDiagnostics.anchorWorld.x, shadowAnchorDiagnostics.anchorWorld.y, shadowAnchorDiagnostics.anchorWorld.z },
		maskW, maskH);
}

void GPUParticles::ObserveMeshSunShadowUtilityAfterDraw(ID3D11DeviceContext* context) noexcept
{
	if (!meshSunShadow || !globals::state || !globals::d3d::device || !context) return;
	meshSunShadow->capture.AfterUtilityDraw(globals::d3d::device, context, globals::state->frameCount);
}

void GPUParticles::FinishMeshSunShadowCapture() noexcept
{
	if (!meshSunShadow || !globals::state || !globals::d3d::context) return;
	meshSunShadow->capture.FinishLateAndSubmitReadback(globals::d3d::context, globals::state->frameCount);
}
