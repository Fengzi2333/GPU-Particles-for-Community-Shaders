#pragma once
#include "ParticleLightState.h"

// Included only by LightLimitFix.cpp: no changes to the ordinary LLF LightData ABI.
namespace ParticleLightDetail
{
	using ParticleShadowDiagnostics::Reason;
	using ParticleShadowDiagnostics::Sample;
	using ParticleShadowDiagnostics::Reject;

	inline ID3D11ShaderResourceView* ShadowView()
	{
		return globals::game::renderer->GetDepthStencilData().depthStencils[RE::RENDER_TARGET_DEPTHSTENCIL::kSHADOWMAPS].depthSRV;
	}

	/** @brief Read raw CPU view/resource metadata even when the ORIGINAL view predicate rejects it. */
	inline void ObserveView(ID3D11ShaderResourceView* view, Sample& sample)
	{
		sample.view = {};
		if (!view) return;
		auto& observed = sample.view;
		observed.present = true;
		D3D11_SHADER_RESOURCE_VIEW_DESC description{};
		view->GetDesc(&description);
		observed.dimension = description.ViewDimension;
		observed.format = description.Format;
		observed.arrayView = description.ViewDimension == D3D11_SRV_DIMENSION_TEXTURE2DARRAY;
		// Never interpret the array union for the engine's possible non-array SRV.
		if (observed.arrayView) {
			observed.mip = description.Texture2DArray.MostDetailedMip;
			observed.viewMipLevels = description.Texture2DArray.MipLevels;
			observed.firstSlice = description.Texture2DArray.FirstArraySlice;
			observed.sliceCount = description.Texture2DArray.ArraySize;
		} else if (description.ViewDimension == D3D11_SRV_DIMENSION_TEXTURE2D) {
			observed.mip = description.Texture2D.MostDetailedMip;
			observed.viewMipLevels = description.Texture2D.MipLevels;
		}
		winrt::com_ptr<ID3D11Resource> resource;
		view->GetResource(resource.put());
		observed.resourcePresent = resource.get() != nullptr;
		if (!resource) return;
		winrt::com_ptr<ID3D11Texture2D> texture;
		if (FAILED(resource->QueryInterface(__uuidof(ID3D11Texture2D), texture.put_void()))) return;
		observed.texturePresent = true;
		D3D11_TEXTURE2D_DESC raw{};
		texture->GetDesc(&raw);
		observed.width = raw.Width; observed.height = raw.Height; observed.textureSlices = raw.ArraySize;
		observed.textureFormat = raw.Format; observed.textureMipLevels = raw.MipLevels; observed.sampleCount = raw.SampleDesc.Count;
	}

	template<class Runtime>
	inline void ObserveLight(RE::BSShadowLight* light, Runtime& runtime, Sample& sample)
	{
		ParticleShadowDiagnostics::ObserveLightSample(light, runtime, sample);
	}

	/** Diagnostic-only mode: preserve legacy observers by default; reuse mode adds no getter calls. */
	enum class DiagnosticMode { Legacy, ReuseMetadata };
	struct ShadowMetadata
	{
		D3D11_TEXTURE2D_DESC texture{};
		D3D11_SHADER_RESOURCE_VIEW_DESC view{};
	};

	/** @brief Describe the original source predicate; reuse diagnostics contain only metadata reached by its gates. */
	inline bool DescribeShadow(ID3D11ShaderResourceView* view, uintptr_t& resourceKey, uint32_t& first, uint32_t& count, uint32_t* width = nullptr, uint32_t* height = nullptr, Sample* diagnostic = nullptr, DiagnosticMode mode = DiagnosticMode::Legacy, ShadowMetadata* metadata = nullptr)
	{
		if (diagnostic && mode == DiagnosticMode::Legacy) ObserveView(view, *diagnostic);
		if (diagnostic && mode == DiagnosticMode::ReuseMetadata) diagnostic->view = {};
		if (!view) return Reject(diagnostic, Reason::ViewNull);
		D3D11_SHADER_RESOURCE_VIEW_DESC srv{};
		view->GetDesc(&srv);
		if (metadata) metadata->view = srv;
		if (diagnostic && mode == DiagnosticMode::ReuseMetadata) {
			auto& observed = diagnostic->view;
			observed.present = true; observed.dimension = srv.ViewDimension; observed.format = srv.Format;
			observed.arrayView = srv.ViewDimension == D3D11_SRV_DIMENSION_TEXTURE2DARRAY;
			if (observed.arrayView) {
				observed.mip = srv.Texture2DArray.MostDetailedMip; observed.viewMipLevels = srv.Texture2DArray.MipLevels;
				observed.firstSlice = srv.Texture2DArray.FirstArraySlice; observed.sliceCount = srv.Texture2DArray.ArraySize;
			} else if (srv.ViewDimension == D3D11_SRV_DIMENSION_TEXTURE2D) {
				observed.mip = srv.Texture2D.MostDetailedMip; observed.viewMipLevels = srv.Texture2D.MipLevels;
			}
		}
		if (srv.ViewDimension != D3D11_SRV_DIMENSION_TEXTURE2DARRAY) return Reject(diagnostic, Reason::ViewDimension);
		if (srv.Texture2DArray.MostDetailedMip != 0) return Reject(diagnostic, Reason::ViewMip);
		winrt::com_ptr<ID3D11Resource> resource;
		view->GetResource(resource.put());
		if (diagnostic && mode == DiagnosticMode::ReuseMetadata) diagnostic->view.resourcePresent = resource.get() != nullptr;
		winrt::com_ptr<ID3D11Texture2D> texture;
		if (FAILED(resource->QueryInterface(__uuidof(ID3D11Texture2D), texture.put_void()))) return Reject(diagnostic, Reason::ViewNotTexture2D);
		D3D11_TEXTURE2D_DESC desc{};
		texture->GetDesc(&desc);
		if (metadata) metadata->texture = desc;
		if (diagnostic && mode == DiagnosticMode::ReuseMetadata) {
			auto& observed = diagnostic->view; observed.texturePresent = true;
			observed.width = desc.Width; observed.height = desc.Height; observed.textureSlices = desc.ArraySize;
			observed.textureFormat = desc.Format; observed.textureMipLevels = desc.MipLevels; observed.sampleCount = desc.SampleDesc.Count;
		}
		if (width) *width = desc.Width;
		if (height) *height = desc.Height;
		first = srv.Texture2DArray.FirstArraySlice;
		count = srv.Texture2DArray.ArraySize;
		resourceKey = reinterpret_cast<uintptr_t>(resource.get());
		if (desc.SampleDesc.Count != 1) return Reject(diagnostic, Reason::ViewMultisampled);
		if (desc.Width <= 1) return Reject(diagnostic, Reason::ViewWidth);
		if (desc.Height <= 3) return Reject(diagnostic, Reason::ViewHeight);
		if (count == 0) return Reject(diagnostic, Reason::ViewEmptySlices);
		if (first >= desc.ArraySize) return Reject(diagnostic, Reason::ViewFirstSlice);
		if (count > desc.ArraySize - first) return Reject(diagnostic, Reason::ViewSliceRange);
		return true;
	}

	/** @brief Apply the original shadow gates; optional reuse diagnostics add no getters or admission changes. */
	template<class Runtime>
	inline bool MakeShadow(RE::BSShadowLight* light, Runtime& runtime, uint32_t first, uint32_t count, LightLimitFix::ParticleShadow& out, std::array<int32_t, 8>& ports, std::array<float, 32>& descriptorTransforms, Sample* diagnostic = nullptr, uint32_t producedSlice = UINT32_MAX, uint32_t producedCoverage = 0, DiagnosticMode mode = DiagnosticMode::Legacy)
	{
		if (diagnostic && mode == DiagnosticMode::Legacy) ObserveLight(light, runtime, *diagnostic);
		if (diagnostic && mode == DiagnosticMode::ReuseMetadata) {
			diagnostic->lightPresent = true; diagnostic->identity = reinterpret_cast<uintptr_t>(light);
			diagnostic->shadowMapCount = light->shadowMapCount;
			diagnostic->descriptorCount = static_cast<uint32_t>(runtime.shadowmapDescriptors.size());
			for (uint32_t index = 0; index < 2 && index < runtime.shadowmapDescriptors.size(); ++index) {
				const auto& descriptor = runtime.shadowmapDescriptors[index];
				auto& observed = diagnostic->descriptors[index];
				observed.target = static_cast<uint32_t>(descriptor.renderTarget);
				observed.slice = descriptor.shadowmapIndex; observed.enabled = descriptor.isEnabled;
				static_assert(sizeof(observed.port) == sizeof(descriptor.port));
				std::memcpy(observed.port.data(), &descriptor.port, sizeof(descriptor.port));
			}
		}
		if (runtime.shadowmapDescriptors.empty()) return Reject(diagnostic, Reason::DescriptorsEmpty);
		if (runtime.shadowmapDescriptors.size() > 2) return Reject(diagnostic, Reason::DescriptorsTooMany);
		if (!light->light) return Reject(diagnostic, Reason::NiLightNull);
		const bool directional = light->GetIsDirectionalLight();
		if (diagnostic && mode == DiagnosticMode::ReuseMetadata && directional) diagnostic->lightTypeFlags |= 1u;
		if (directional) return Reject(diagnostic, Reason::Directional);
		uintptr_t resource{}; uint32_t base{}, slices{}, width{}, height{};
		if (!DescribeShadow(ShadowView(), resource, base, slices, &width, &height, diagnostic, mode)) return false;
		ports = {};
		descriptorTransforms = {};
		auto& desc = runtime.shadowmapDescriptors[0];
		if (!desc.isEnabled) return Reject(diagnostic, Reason::DescriptorDisabled);
		if (desc.renderTarget != RE::RENDER_TARGET_DEPTHSTENCIL::kSHADOWMAPS) return Reject(diagnostic, Reason::DescriptorTarget);
		const bool proven = producedSlice != UINT32_MAX;
		const uint32_t actualSlice = proven ? producedSlice : desc.shadowmapIndex;
		if (actualSlice < first) return Reject(diagnostic, Reason::DescriptorSliceBefore);
		if (actualSlice - first >= count) return Reject(diagnostic, Reason::DescriptorSliceRange);
		const bool parabolic = light->GetIsParabolicLight();
		if (diagnostic && mode == DiagnosticMode::ReuseMetadata && parabolic) diagnostic->lightTypeFlags |= 2u;
		if (!parabolic) {
			const bool frustum = light->GetIsFrustumLight();
			if (diagnostic && mode == DiagnosticMode::ReuseMetadata && frustum) diagnostic->lightTypeFlags |= 4u;
			if (!frustum) return Reject(diagnostic, Reason::LightType);
		}
		if (light->shadowMapCount == 0) return Reject(diagnostic, Reason::ShadowCountZero);
		if (light->shadowMapCount > 2) return Reject(diagnostic, Reason::ShadowCountTooMany);
		if (proven && !(producedCoverage & 4u) &&
			(!(parabolic && light->shadowMapCount == 2) || (producedCoverage & 3u) != 3u))
			return Reject(diagnostic, Reason::ViewportHeight);
		const float radius = light->light->GetLightRuntimeData().radius.x;
		const float bias = runtime.shadowBiasScale * 0.00025f;
		if (diagnostic && mode == DiagnosticMode::ReuseMetadata) { diagnostic->radius = radius; diagnostic->bias = bias; }
		if (!std::isfinite(radius)) return Reject(diagnostic, Reason::RadiusNonfinite);
		if (radius <= 0) return Reject(diagnostic, Reason::RadiusNonpositive);
		if (!std::isfinite(bias)) return Reject(diagnostic, Reason::BiasNonfinite);
		if (bias < 0) return Reject(diagnostic, Reason::BiasNegative);
		if (bias > 1) return Reject(diagnostic, Reason::BiasTooLarge);
		const auto* matrix = reinterpret_cast<const DirectX::XMFLOAT4X4*>(&desc.lightTransform);
		const float* values = reinterpret_cast<const float*>(matrix);
		for (uint32_t i = 0; i < 16; ++i) if (!std::isfinite(values[i])) return Reject(diagnostic, Reason::MatrixNonfinite);
		const auto transform = DirectX::XMLoadFloat4x4(matrix);
		const float determinant = DirectX::XMVectorGetX(DirectX::XMMatrixDeterminant(transform));
		if (!std::isfinite(determinant) || std::abs(determinant) < 1e-20f) return Reject(diagnostic, Reason::MatrixDeterminant);
		// Physical descriptor slots are absolute texture slices, not maskIndex or SRV-local indices.
		// All descriptors of a dual paraboloid must refer to the same packed slice.
		uint32_t partIndex = 0;
		for (auto& part : runtime.shadowmapDescriptors) {
			if (!part.isEnabled) return Reject(diagnostic, Reason::PartDisabled, partIndex);
			if (!proven && part.shadowmapIndex != desc.shadowmapIndex) return Reject(diagnostic, Reason::PartSlice, partIndex);
			if (part.renderTarget != desc.renderTarget) return Reject(diagnostic, Reason::PartTarget, partIndex);
			std::memcpy(ports.data() + partIndex * 4, &part.port, sizeof(part.port));
			std::memcpy(descriptorTransforms.data() + partIndex * 16, &part.lightTransform, sizeof(part.lightTransform));
			for (uint32_t element = 0; element < 16; ++element)
				if (!std::isfinite(descriptorTransforms[partIndex * 16 + element])) return Reject(diagnostic, Reason::PartMatrixNonfinite, partIndex);
			const auto* rectangle = ports.data() + partIndex * 4;
			if (rectangle[0] < 0 || rectangle[1] < 0 || rectangle[2] < 0 || rectangle[3] < 0) return Reject(diagnostic, Reason::ViewportNegative, partIndex);
			if (static_cast<uint32_t>(rectangle[0]) > width || static_cast<uint32_t>(rectangle[1]) > width) return Reject(diagnostic, Reason::ViewportXOutside, partIndex);
			if (static_cast<uint32_t>(rectangle[2]) > height || static_cast<uint32_t>(rectangle[3]) > height) return Reject(diagnostic, Reason::ViewportYOutside, partIndex);
			if (part.port.GetWidth() != static_cast<int32_t>(width)) return Reject(diagnostic, Reason::ViewportWidth, partIndex);
			if (part.port.GetHeight() != static_cast<int32_t>(height) &&
				!(parabolic && light->shadowMapCount == 2 && part.port.GetHeight() == static_cast<int32_t>(height / 2))) return Reject(diagnostic, Reason::ViewportHeight, partIndex);
			++partIndex;
		}
		out = {};
		std::memcpy(&out.transform, matrix, sizeof(out.transform));
		out.parameters = { parabolic ? (light->shadowMapCount == 2 ? 2.f : 1.f) : 0.f, radius, bias, 1.f };
		out.metadata[0] = actualSlice - first;
		out.metadata[1] = globals::state->frameCount;
		return true;
	}

	/** @brief Explain a failed ORIGINAL ownership gate; this helper does not decide admission. */
	inline Reason OwnershipReason(bool sameView, const ParticleLightState::ShadowOwnership& ownership, uintptr_t identity, uintptr_t resource, uint32_t frame, uint32_t first, uint32_t count)
	{
		if (!sameView) return Reason::ViewChanged;
		if (!ownership.rendered) return Reason::OwnershipNotRendered;
		if (!ownership.identity || ownership.identity != identity) return Reason::OwnershipIdentity;
		if (!ownership.resource) return Reason::OwnershipResourceNull;
		if (ownership.resource != resource) return Reason::ResourceChanged;
		if (ownership.frame != frame) return Reason::FrameChanged;
		if (ownership.slice < first) return Reason::SlotBefore;
		if (ownership.slice - first >= count) return Reason::SlotOutside;
		return Reason::None;
	}
}

void LightLimitFix::CaptureParticleShadow(RE::BSShadowLight* light) noexcept
{
	using namespace ParticleShadowDiagnostics;
	Sample diagnostic;
	auto& phase = particleShadowDiagnostics.capture;
	try {
		if (REL::Module::IsVR()) ParticleLightDetail::ObserveLight(light, light->GetVRRuntimeData(), diagnostic);
		else ParticleLightDetail::ObserveLight(light, light->GetRuntimeData(), diagnostic);
		RecordWriteSample(globals::state->frameCount, WriteKind::EarlyPrepass, diagnostic);
		auto* view = ParticleLightDetail::ShadowView();
		uintptr_t resource{}; uint32_t first{}, count{};
		if (!ParticleLightDetail::DescribeShadow(view, resource, first, count, nullptr, nullptr, &diagnostic)) { phase.Reject(diagnostic); return; }
		ParticleShadowCapture capture{};
		const bool valid = REL::Module::IsVR() ?
			ParticleLightDetail::MakeShadow(light, light->GetVRRuntimeData(), first, count, capture.data, capture.ports, capture.descriptorTransforms, &diagnostic) :
			ParticleLightDetail::MakeShadow(light, light->GetRuntimeData(), first, count, capture.data, capture.ports, capture.descriptorTransforms, &diagnostic);
		if (!valid) { phase.Reject(diagnostic); return; }
		capture.light.reset(light);
		capture.view.copy_from(view);
		capture.ownership = { reinterpret_cast<uintptr_t>(light), resource, globals::state->frameCount, first + capture.data.metadata[0], true };
		particleShadowCaptures.push_back(std::move(capture));
		++phase.captured;
	} catch (...) {
		diagnostic.reason = Reason::CaptureException; phase.Reject(diagnostic);
		// Original fallback: a missing shadow never removes the light or escapes into the game.
	}
}

void LightLimitFix::EarlyPrepass()
{
	using namespace ParticleShadowDiagnostics;
	++particleShadowDiagnostics.earlyCalls;
	auto& phase = particleShadowDiagnostics.capture;
	phase.Begin(globals::state->frameCount);
	// Deferred::Main_RenderShadowMaps calls EarlyPrepass AFTER the original shadow producer.
	particleShadowCaptures.clear();
	particleSnapshot.publication.complete = false;
	Sample diagnostic;
	if (!loaded) { diagnostic.reason = Reason::FeatureNotLoaded; phase.Reject(diagnostic); return; }
	if (!globals::game::smState) { diagnostic.reason = Reason::SceneStateNull; phase.Reject(diagnostic); return; }
	if (!globals::game::smState->shadowSceneNode[0]) { diagnostic.reason = Reason::SceneNodeNull; phase.Reject(diagnostic); return; }
	for (auto& light : globals::game::smState->shadowSceneNode[0]->GetRuntimeData().activeShadowLights) {
		++phase.candidates;
		if (!light) { diagnostic.reason = Reason::CandidateNull; phase.Reject(diagnostic, false); }
		else if (!light->IsShadowLight()) { diagnostic.reason = Reason::CandidateNotShadow; phase.Reject(diagnostic, false); }
		else CaptureParticleShadow(static_cast<RE::BSShadowLight*>(light.get()));
	}
	// Ambiguous slot ownership is never advertised (including duplicate light entries).
	for (size_t i = 0; i < particleShadowCaptures.size(); ++i)
		for (size_t j = i + 1; j < particleShadowCaptures.size(); ++j)
			if (particleShadowCaptures[i].ownership.slice == particleShadowCaptures[j].ownership.slice) {
				phase.duplicateInvalidations += particleShadowCaptures[i].ownership.rendered;
				phase.duplicateInvalidations += particleShadowCaptures[j].ownership.rendered;
				particleShadowCaptures[i].ownership.rendered = false;
				particleShadowCaptures[j].ownership.rendered = false;
			}
}

void LightLimitFix::GetParticleShadows(std::vector<ParticleShadow>& records, ID3D11ShaderResourceView*& view) const
{
	using namespace ParticleShadowDiagnostics;
	++particleShadowDiagnostics.consumeCalls;
	auto& phase = particleShadowDiagnostics.consume;
	phase.Begin(globals::state->frameCount);
	Sample currentView;
	try { records.assign(particleSnapshot.lights.size(), {}); }
	catch (...) { currentView.reason = Reason::ConsumeException; phase.Reject(currentView); throw; }
	view = nullptr;
	auto* current = ParticleLightDetail::ShadowView();
	uintptr_t resource{}; uint32_t first{}, count{};
	// The one-shot observer must also see identities when the ORIGINAL SRV gate rejects.
	// Keep it after records.assign (including its original exception behavior), and isolate
	// observation failures from admission counters, neutral outputs and return decisions.
	if (writeTrace.Active(globals::state->frameCount)) {
		for (size_t index = 0; index < records.size() && index < particleSnapshot.identities.size(); ++index) {
			try {
				auto* identity = particleSnapshot.identities[index].get();
				if (!identity || !identity->IsShadowLight()) continue;
				auto* light = static_cast<RE::BSShadowLight*>(identity);
				Sample observed;
				if (REL::Module::IsVR()) ParticleLightDetail::ObserveLight(light, light->GetVRRuntimeData(), observed);
				else ParticleLightDetail::ObserveLight(light, light->GetRuntimeData(), observed);
				RecordWriteSample(globals::state->frameCount, WriteKind::Consume, observed);
			} catch (...) { writeTrace.truncated = true; }
		}
	}
	if (!ParticleLightDetail::DescribeShadow(current, resource, first, count, nullptr, nullptr, &currentView)) { phase.Reject(currentView); return; }
	for (size_t i = 0; i < records.size(); ++i) {
		auto* identity = particleSnapshot.identities[i].get();
		Sample diagnostic = currentView;
		if (!identity) { diagnostic.reason = Reason::IdentityNull; phase.Reject(diagnostic, false); continue; }
		if (!identity->IsShadowLight()) { diagnostic.reason = Reason::IdentityNotShadow; phase.Reject(diagnostic, false); continue; }
		++phase.candidates;
		auto* light = static_cast<RE::BSShadowLight*>(identity);
		if (REL::Module::IsVR()) ParticleLightDetail::ObserveLight(light, light->GetVRRuntimeData(), diagnostic);
		else ParticleLightDetail::ObserveLight(light, light->GetRuntimeData(), diagnostic);
		bool foundIdentity = false;
		for (auto& capture : particleShadowCaptures) {
			const bool related = capture.light.get() == identity || capture.ownership.identity == reinterpret_cast<uintptr_t>(identity);
			foundIdentity |= related;
			if (capture.view.get() != current || !capture.ownership.Ready(reinterpret_cast<uintptr_t>(identity), resource, globals::state->frameCount, first, count)) {
				if (related) {
					diagnostic.reason = ParticleLightDetail::OwnershipReason(capture.view.get() == current, capture.ownership, reinterpret_cast<uintptr_t>(identity), resource, globals::state->frameCount, first, count);
					phase.Reject(diagnostic);
				}
				continue;
			}
			ParticleShadow verified{};
			std::array<int32_t, 8> ports{};
			std::array<float, 32> descriptorTransforms{};
			const bool valid = REL::Module::IsVR() ?
				ParticleLightDetail::MakeShadow(light, light->GetVRRuntimeData(), first, count, verified, ports, descriptorTransforms, &diagnostic) :
				ParticleLightDetail::MakeShadow(light, light->GetRuntimeData(), first, count, verified, ports, descriptorTransforms, &diagnostic);
			if (valid && ports == capture.ports && descriptorTransforms == capture.descriptorTransforms && std::memcmp(&verified, &capture.data, sizeof(verified)) == 0) {
				records[i] = verified;
				view = current;
				++phase.accepted;
			} else if (!valid) {
				phase.Reject(diagnostic);
				++phase.reasons[static_cast<size_t>(Reason::RevalidationRejected)];
			} else { diagnostic.reason = Reason::ContentChanged; phase.Reject(diagnostic); }
			break;
		}
		if (!foundIdentity) { diagnostic.reason = Reason::IdentityMissing; phase.Reject(diagnostic); }
	}
}

void LightLimitFix::CaptureParticleRooms()
{
	particleSnapshot.rooms.clear();
	auto add = [&](RE::BSMultiBound* bound, uint32_t index) {
		if (!bound || !bound->data) { ++particleSnapshot.unsupportedRooms; return; }
		auto* box = netimmerse_cast<RE::BSMultiBoundAABB*>(bound->data.get());
		if (!box || index >= 128) { ++particleSnapshot.unsupportedRooms; return; }
		ParticleRoom room{};
		room.center = { box->center.x, box->center.y, box->center.z, 0 };
		room.extent = { box->size.x, box->size.y, box->size.z, 0 };
		room.axes[0].x = room.axes[1].y = room.axes[2].z = 1;
		if (auto* oriented = netimmerse_cast<RE::BSMultiBoundOBB*>(box)) {
			for (uint32_t r = 0; r < 3; ++r)
				room.axes[r] = { oriented->rotation.entry[0][r], oriented->rotation.entry[1][r], oriented->rotation.entry[2][r], 0 };
		}
		bool valid = true;
		for (auto value : { room.center.x, room.center.y, room.center.z, room.extent.x, room.extent.y, room.extent.z }) valid &= std::isfinite(value);
		valid &= room.extent.x > 0 && room.extent.y > 0 && room.extent.z > 0;
		for (auto& axis : room.axes) {
			const float length = axis.x * axis.x + axis.y * axis.y + axis.z * axis.z;
			valid &= std::isfinite(length) && std::abs(length - 1) < 0.01f;
		}
		if (!valid) { ++particleSnapshot.unsupportedRooms; return; }
		room.metadata[0] = index;
		particleSnapshot.rooms.push_back(room);
	};
	for (auto& [node, index] : roomNodes) {
		auto* boundNode = netimmerse_cast<RE::BSMultiBoundNode*>(node);
		if (!boundNode) { ++particleSnapshot.unsupportedRooms; continue; }
		add(boundNode->GetRuntimeData().multiBound.get(), index);
		if (auto* room = netimmerse_cast<RE::BSMultiBoundRoom*>(node)) {
			// CommonLib's derived fields lack a universal VR accessor. Explicit member offsets
			// avoid calling the VR-incompatible GetMultiBoundRoom/QPointWithin vtables.
			auto& joined = REL::RelocateMember<RE::NiTPointerList<RE::NiPointer<RE::BSMultiBound>>>(room, 0x168, 0x190);
			for (auto& bound : joined) add(bound.get(), index);
		}
	}
}
