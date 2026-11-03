#pragma once
#include <cstdint>
#include <cstring>

namespace ParticleLightState
{
	/** @brief Dispatch dimensions shared by production and the GPU capacity regression. */
	struct DispatchShape { uint32_t x, y; };
	inline DispatchShape PointDispatch(uint32_t capacity)
	{
		// 1024 groups per row: the legal 4194304-slot maximum is exactly 1024 x 64.
		// Keep the row width in PointLightingCS.hlsl synchronized with this value.
		constexpr uint32_t groupsPerRow = 1024;
		const uint32_t groups = capacity / 64 + (capacity % 64 != 0);
		return { groups < groupsPerRow ? groups : groupsPerRow,
			groups / groupsPerRow + (groups % groupsPerRow != 0) };
	}

	/** @brief Executes optional particle-only work, independent of ordinary LLF work. */
	struct SidecarWork
	{
		bool available = true;
		template<class Work> void Try(Work&& work) noexcept
		{
			if (!available) return;
			try { work(); }
			catch (...) { available = false; }
		}
	};

	/** @brief Exact producer epoch required before a particle may consume LLF data. */
	struct Publication
	{
		uint32_t frame{};
		uint32_t count{};
		bool complete{};
		/** @brief Reject incomplete, stale or oversized publications, including valid empty frames. */
		bool Ready(uint32_t currentFrame, uint32_t capacity) const
		{
			return complete && frame == currentFrame && count <= capacity;
		}
	};

	/** @brief Ownership of an engine-produced local shadow slice; never a mask channel. */
	struct ShadowOwnership
	{
		uintptr_t identity{};
		uintptr_t resource{};
		uint32_t frame{};
		uint32_t slice{};
		bool rendered{};
		/** @brief Match current identity/resource/frame and a checked SRV-relative slice. */
		bool Ready(uintptr_t light, uintptr_t texture, uint32_t currentFrame, uint32_t firstSlice, uint32_t sliceCount) const
		{
			return rendered && identity != 0 && identity == light && resource != 0 && resource == texture &&
				frame == currentFrame && slice >= firstSlice && slice - firstSlice < sliceCount;
		}
	};
}

// Fixed-size, CPU-only local-shadow diagnostic data. Kept beside the existing
// publication contract so this diagnostic-only change needs no new build target.
#include <array>
#include <cstddef>
namespace ParticleShadowDiagnostics
{
#define PARTICLE_SHADOW_REASONS(X) \
 X(None) X(FeatureNotLoaded) X(SceneStateNull) X(SceneNodeNull) X(CandidateNull) X(CandidateNotShadow) \
 X(ViewNull) X(ViewDimension) X(ViewMip) X(ViewResourceNull) X(ViewNotTexture2D) X(ViewMultisampled) \
 X(ViewWidth) X(ViewHeight) X(ViewEmptySlices) X(ViewFirstSlice) X(ViewSliceRange) \
 X(DescriptorsEmpty) X(DescriptorsTooMany) X(NiLightNull) X(Directional) X(DescriptorDisabled) \
 X(DescriptorTarget) X(DescriptorSliceBefore) X(DescriptorSliceRange) X(LightType) X(ShadowCountZero) \
 X(ShadowCountTooMany) X(RadiusNonfinite) X(RadiusNonpositive) X(BiasNonfinite) X(BiasNegative) \
 X(BiasTooLarge) X(MatrixNonfinite) X(MatrixDeterminant) X(PartDisabled) X(PartSlice) X(PartTarget) \
 X(PartMatrixNonfinite) X(ViewportNegative) X(ViewportXOutside) X(ViewportYOutside) X(ViewportWidth) \
 X(ViewportHeight) X(CaptureException) X(IdentityNull) X(IdentityNotShadow) X(IdentityMissing) \
 X(ViewChanged) X(OwnershipNotRendered) X(OwnershipIdentity) X(OwnershipResourceNull) X(ResourceChanged) \
 X(FrameChanged) X(SlotBefore) X(SlotOutside) X(RevalidationRejected) X(ContentChanged) X(ConsumeException)
	enum class Reason : uint32_t {
#define PARTICLE_SHADOW_ENUM(name) name,
		PARTICLE_SHADOW_REASONS(PARTICLE_SHADOW_ENUM)
#undef PARTICLE_SHADOW_ENUM
		Count
	};
	/** @brief Stable machine-readable reason codes, not translated prose. */
	inline const char* Name(Reason reason) noexcept
	{
		static constexpr const char* names[] = {
#define PARTICLE_SHADOW_NAME(name) #name,
			PARTICLE_SHADOW_REASONS(PARTICLE_SHADOW_NAME)
#undef PARTICLE_SHADOW_NAME
		};
		const auto index = static_cast<size_t>(reason);
		return index < std::size(names) ? names[index] : "InvalidReason";
	}
#undef PARTICLE_SHADOW_REASONS
	/** @brief Raw CPU metadata. Array fields are meaningful only when arrayView is true. */
	struct ViewSample
	{
		bool present{}, arrayView{}, resourcePresent{}, texturePresent{};
		uint32_t dimension{}, format{}, mip{}, viewMipLevels{}, firstSlice{}, sliceCount{};
		uint32_t width{}, height{}, textureSlices{}, textureFormat{}, textureMipLevels{}, sampleCount{};
	};
	struct DescriptorSample
	{
		uint32_t target{}, slice{}, enabled{};
		std::array<int32_t, 4> port{};
	};
	/** @brief First relevant rejection; safe for empty/missing descriptors and allocation-free. */
	struct Sample
	{
		bool present{}, lightPresent{};
		Reason reason{};
		uintptr_t identity{};
		uint32_t lightTypeFlags{}, shadowMapCount{}, descriptorCount{}, failedPart{};
		float radius{}, bias{};
		std::array<DescriptorSample, 2> descriptors{};
		ViewSample view;
	};
	/** @brief Latest invocation counters with explicit frame and same-frame invocation count. */
	struct Phase
	{
		bool called{};
		uint32_t frame{}, callsInFrame{}, candidates{}, captured{}, duplicateInvalidations{}, accepted{};
		std::array<uint32_t, static_cast<size_t>(Reason::Count)> reasons{};
		Sample first;
		void Begin(uint32_t currentFrame) noexcept
		{
			const uint32_t calls = called && frame == currentFrame ? callsInFrame + 1 : 1;
			*this = {};
			called = true; frame = currentFrame; callsInFrame = calls;
		}
		void Reject(const Sample& sample, bool relevant = true) noexcept
		{
			const auto index = static_cast<size_t>(sample.reason);
			if (index < reasons.size()) ++reasons[index];
			// Keep directional rejections in totals, but reserve the detailed sample for local lights.
			if (relevant && !(sample.lightPresent && (sample.lightTypeFlags & 1u)) && !first.present) { first = sample; first.present = true; }
		}
	};
	struct State { uint64_t earlyCalls{}, consumeCalls{}; Phase capture, consume; };

	enum class WriteKind : uint32_t { RenderEntry, Draw, RenderExit, EarlyPrepass, Consume };
	enum class WriteStatus : uint32_t { Idle, Armed, Collecting, Complete };
	struct DepthViewSample { uint32_t dimension{}, format{}, mip{}, firstSlice{}, sliceCount{}; bool arrayView{}; };
	/** @brief Decode only the active D3D11 DSV union member (dimensions 0..6). */
	template<class Description> inline DepthViewSample DecodeDepthView(const Description& description) noexcept
	{
		DepthViewSample result{};
		result.dimension = static_cast<uint32_t>(description.ViewDimension);
		result.format = static_cast<uint32_t>(description.Format);
		switch (result.dimension) {
		case 1: result.mip = description.Texture1D.MipSlice; break;
		case 2:
			result.arrayView = true; result.mip = description.Texture1DArray.MipSlice;
			result.firstSlice = description.Texture1DArray.FirstArraySlice; result.sliceCount = description.Texture1DArray.ArraySize; break;
		case 3: result.mip = description.Texture2D.MipSlice; break;
		case 4:
			result.arrayView = true; result.mip = description.Texture2DArray.MipSlice;
			result.firstSlice = description.Texture2DArray.FirstArraySlice; result.sliceCount = description.Texture2DArray.ArraySize; break;
		case 6:
			result.arrayView = true; result.firstSlice = description.Texture2DMSArray.FirstArraySlice;
			result.sliceCount = description.Texture2DMSArray.ArraySize; break;
		default: break; // UNKNOWN and Texture2DMS have no mip or array fields.
		}
		return result;
	}
	struct WriteViewport { float TopLeftX{}, TopLeftY{}, Width{}, Height{}, MinDepth{}, MaxDepth{}; };
	struct WriteEvent
	{
		WriteKind kind{};
		Sample light;
		uintptr_t depthView{}, resource{};
		DepthViewSample depth;
		ViewSample texture;
		uint32_t viewportCount{}, draws{1};
		std::array<WriteViewport, 16> viewports{};
	};
	inline thread_local uintptr_t currentWriteLight{};
	/** @brief Thread-local identity restored on every exit, including nested exceptions. */
	struct WriteLightScope
	{
		uintptr_t previous;
		explicit WriteLightScope(uintptr_t light) noexcept : previous(currentWriteLight) { currentWriteLight = light; }
		~WriteLightScope() { currentWriteLight = previous; }
		WriteLightScope(const WriteLightScope&) = delete;
		WriteLightScope& operator=(const WriteLightScope&) = delete;
	};
	struct WriteTrace
	{
		WriteStatus status{};
		uint32_t frame{}, count{};
		bool truncated{}, producerActive{};
		std::array<WriteEvent, 64> events{};
		/** @brief Session-only request; capture starts at the next full main-shadow entry. */
		void Arm() noexcept { status = WriteStatus::Armed; }
		/** @brief Retain one full frame; next main-shadow entry seals it without rearming. */
		void Begin(uint32_t currentFrame) noexcept
		{
			if (status == WriteStatus::Collecting && frame != currentFrame) status = WriteStatus::Complete;
			if (status != WriteStatus::Armed) return;
			frame = currentFrame; count = 0; truncated = false; status = WriteStatus::Collecting; producerActive = true;
		}
		/** @brief Stop draw queries while still allowing post-producer descriptor observations. */
		void EndProducer() noexcept { producerActive = false; }
		/** @brief Reject stale callbacks and terminate the one-shot even without a consumer. */
		bool Active(uint32_t currentFrame) noexcept
		{
			if (status == WriteStatus::Collecting && frame != currentFrame) status = WriteStatus::Complete;
			return status == WriteStatus::Collecting;
		}
		/** @brief Append bounded evidence; identical draws aggregate without losing phase ordering. */
		void Add(uint32_t currentFrame, const WriteEvent& event) noexcept
		{
			if (!Active(currentFrame) || !event.light.identity || (event.light.lightTypeFlags & 1u)) return;
			if (event.kind == WriteKind::Draw && count != 0 && !truncated) {
				// Only adjacent writes may coalesce: A/B/A and Render boundaries are evidence.
				auto& previous = events[count - 1];
				const auto sameView = [](const ViewSample& a, const ViewSample& b) {
					return a.present == b.present && a.arrayView == b.arrayView && a.resourcePresent == b.resourcePresent && a.texturePresent == b.texturePresent &&
						a.dimension == b.dimension && a.format == b.format && a.mip == b.mip && a.viewMipLevels == b.viewMipLevels && a.firstSlice == b.firstSlice && a.sliceCount == b.sliceCount &&
						a.width == b.width && a.height == b.height && a.textureSlices == b.textureSlices && a.textureFormat == b.textureFormat && a.textureMipLevels == b.textureMipLevels && a.sampleCount == b.sampleCount;
				};
				const auto& a = previous.depth; const auto& b = event.depth;
				const auto& firstLight = previous.light; const auto& nextLight = event.light;
				bool same = previous.kind == WriteKind::Draw && previous.depthView == event.depthView && previous.resource == event.resource && previous.viewportCount == event.viewportCount &&
					a.dimension == b.dimension && a.format == b.format && a.mip == b.mip && a.firstSlice == b.firstSlice && a.sliceCount == b.sliceCount && a.arrayView == b.arrayView &&
					sameView(previous.texture, event.texture) && sameView(firstLight.view, nextLight.view) &&
					firstLight.present == nextLight.present && firstLight.lightPresent == nextLight.lightPresent && firstLight.reason == nextLight.reason && firstLight.identity == nextLight.identity &&
					firstLight.lightTypeFlags == nextLight.lightTypeFlags && firstLight.shadowMapCount == nextLight.shadowMapCount && firstLight.descriptorCount == nextLight.descriptorCount &&
					firstLight.failedPart == nextLight.failedPart && firstLight.radius == nextLight.radius && firstLight.bias == nextLight.bias;
				for (size_t part = 0; part < 2; ++part) {
					const auto& first = firstLight.descriptors[part]; const auto& next = nextLight.descriptors[part];
					same &= first.target == next.target && first.slice == next.slice && first.enabled == next.enabled && first.port == next.port;
				}
				for (size_t port = 0; port < event.viewports.size(); ++port) {
					const auto& first = previous.viewports[port]; const auto& next = event.viewports[port];
					same &= first.TopLeftX == next.TopLeftX && first.TopLeftY == next.TopLeftY && first.Width == next.Width && first.Height == next.Height && first.MinDepth == next.MinDepth && first.MaxDepth == next.MaxDepth;
				}
				if (same) { previous.draws += event.draws; return; }
			}
			if (count == events.size()) { truncated = true; return; }
			events[count++] = event;
		}
		/** @brief The expensive CPU D3D query is unreachable while idle, armed or outside a local scope. */
		template<class Query> void Draw(uint32_t currentFrame, uintptr_t light, Query&& query) noexcept
		{
			if (!Active(currentFrame) || !producerActive || !light) return;
			try { Add(currentFrame, query()); }
			catch (...) { truncated = true; } // Diagnostic failure cannot escape into the engine.
		}
	};
	/** @brief Main producer window; nested calls and exceptions restore the outer query window. */
	struct WriteProducerScope
	{
		WriteTrace& trace;
		bool previous;
		WriteProducerScope(WriteTrace& target, uint32_t frame) noexcept : trace(target), previous(target.producerActive) { trace.Begin(frame); }
		~WriteProducerScope() { if (!previous) trace.EndProducer(); }
		WriteProducerScope(const WriteProducerScope&) = delete;
		WriteProducerScope& operator=(const WriteProducerScope&) = delete;
	};
	inline WriteTrace writeTrace;
	/** @brief Add a same-frame light snapshot without touching shadow admission policy. */
	inline void RecordWriteSample(uint32_t frame, WriteKind kind, const Sample& light) noexcept
	{
		if (!writeTrace.Active(frame)) return;
		WriteEvent event; event.kind = kind; event.light = light; event.draws = 0;
		writeTrace.Add(frame, event);
	}
	/** @brief Snapshot a scoped engine light at Render entry/exit; CPU metadata only. */
	void RecordWriteLight(uint32_t frame, WriteKind kind, uintptr_t light) noexcept;
	/** @brief Common descriptor observer, shared by existing diagnostics and the write trace. */
	template<class Light, class Runtime> inline void ObserveLightSample(Light* light, Runtime& runtime, Sample& sample)
	{
		sample.lightPresent = true;
		sample.identity = reinterpret_cast<uintptr_t>(light);
		sample.lightTypeFlags = (light->GetIsDirectionalLight() ? 1u : 0u) | (light->GetIsParabolicLight() ? 2u : 0u) | (light->GetIsFrustumLight() ? 4u : 0u);
		sample.shadowMapCount = light->shadowMapCount;
		sample.descriptorCount = static_cast<uint32_t>(runtime.shadowmapDescriptors.size());
		sample.bias = runtime.shadowBiasScale * 0.00025f;
		if (light->light) sample.radius = light->light->GetLightRuntimeData().radius.x;
		for (uint32_t index = 0; index < 2 && index < runtime.shadowmapDescriptors.size(); ++index) {
			const auto& descriptor = runtime.shadowmapDescriptors[index];
			auto& observed = sample.descriptors[index];
			observed.target = static_cast<uint32_t>(descriptor.renderTarget);
			observed.slice = descriptor.shadowmapIndex; observed.enabled = descriptor.isEnabled;
			static_assert(sizeof(observed.port) == sizeof(descriptor.port));
			std::memcpy(observed.port.data(), &descriptor.port, sizeof(descriptor.port));
		}
	}
	inline bool Reject(Sample* sample, Reason reason, uint32_t part = 0) noexcept
	{
		if (sample) { sample->reason = reason; sample->failedPart = part; }
		return false;
	}
}
