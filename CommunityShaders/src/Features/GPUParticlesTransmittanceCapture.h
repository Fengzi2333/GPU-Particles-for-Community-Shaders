#pragma once
#include "GPUParticlesTransmittanceData.h"
#include "GPUParticlesTransmittanceCaptureProbes.h"
#include "GPUParticlesTransmittanceCaptureReplay.h"
#include "Utils/D3D.h"
#include <wrl/client.h>
#include <iomanip>
#include <sstream>
#include <string>

namespace GPUParticlesTransmittance
{
	/** @brief Temporary render-thread-only, manually requested production evidence. Never grants stale Field authority. */
	class Capture
	{
		template <class T> using Ptr = Microsoft::WRL::ComPtr<T>;
	public:
		enum class Status { Idle, Pending, NotReady, Timeout, Error, Invalidated, Unsupported, CompletedEmpty, CompletedNonzero };
		static constexpr uint32_t MaximumBatches = 8, MaximumSamples = 8, TimeoutFrames = 180;
		struct Statistic
		{
			uint32_t nonzero = 0, maximumBits = 0, nan = 0, infinity = 0, negative = 0, visited = 0, token = 0, marker = 0;
			/** @brief Largest finite value (when visited exceeds NaN+Inf), decoded without epsilon or visualization cap. */
			float Maximum() const { float v; std::memcpy(&v, &maximumBits, sizeof(v)); return v; }
		};
		static_assert(sizeof(Statistic) == 32);
		// Byte-for-byte mirrors; offsets are also pinned to the owning GPUParticles types at the integration point.
		struct Particle { DirectX::XMFLOAT3 position; float life; DirectX::XMFLOAT3 velocity; float maxLife; float size; DirectX::XMFLOAT3 color; uint32_t emitter; float padding[3]; };
		struct Material { DirectX::XMFLOAT4 size[4], color[4], position, soft; DirectX::XMUINT4 slots; DirectX::XMFLOAT4 uv, light, baseOpacity, emission, parameters; DirectX::XMUINT4 textures; };
		static_assert(sizeof(Particle) == 64 && sizeof(Material) == 272 && offsetof(Particle, emitter) == 48 && offsetof(Material, parameters) == 240);
		struct Sample
		{
			uint32_t batch = 0, flattened = 0, slot = 0, rangeIndex = 0;
			Range range{};
			GPUParticlesVolume::Metadata cpuMetadata{}, metadata{};
			Particle particle{};
			Material material{};
			Constants constants{};
		};
		struct Commands { uint32_t dispatch = 0, copy = 0, query = 0, draw = 0; };
	private:
		/** Capture-only guard: no changes to inherited predication on any real production command. */
		class State
		{
			ID3D11DeviceContext* context;
			Ptr<ID3D11Predicate> predicate;
			BOOL comparison = FALSE;
			Ptr<ID3D11ComputeShader> shader;
			ID3D11ClassInstance* instances[256]{};
			UINT count = 256;
			Ptr<ID3D11ShaderResourceView> view;
			Ptr<ID3D11UnorderedAccessView> output;
			Ptr<ID3D11Buffer> constants;
		public:
			explicit State(ID3D11DeviceContext* c) : context(c)
			{
				c->GetPredication(&predicate, &comparison);
				c->CSGetShader(&shader, instances, &count);
				c->CSGetShaderResources(0, 1, &view);
				c->CSGetUnorderedAccessViews(0, 1, &output);
				c->CSGetConstantBuffers(4, 1, &constants);
				c->SetPredication(nullptr, FALSE);
			}
			~State()
			{
				ID3D11ShaderResourceView* empty = nullptr;
				ID3D11UnorderedAccessView* none = nullptr;
				context->CSSetShaderResources(0, 1, &empty);
				context->CSSetUnorderedAccessViews(0, 1, &none, nullptr);
				auto* v = view.Get(); auto* u = output.Get(); auto* b = constants.Get();
				const UINT preserve = UINT(-1);
				context->CSSetUnorderedAccessViews(0, 1, &u, &preserve);
				context->CSSetShaderResources(0, 1, &v);
				context->CSSetConstantBuffers(4, 1, &b);
				context->CSSetShader(shader.Get(), instances, count);
				for (UINT i = 0; i < count; ++i) instances[i]->Release();
				context->SetPredication(predicate.Get(), comparison);
			}
			State(const State&) = delete;
		};
		struct Readback { Ptr<ID3D11Buffer> staging; std::vector<unsigned char> bytes; bool ready = false; };
		struct SampleReadback { Readback particle, material, metadata, range, constants; };
		Status status = Status::Idle;
		std::string detail;
		HRESULT lastResult = S_OK;
		uint32_t requestedFrame = 0, captureFrame = 0, lastPoll = UINT32_MAX, token = 0, batches = 0, capturedBatches = 0, eligibleSlots = 0, rangeCount = 0;
		bool begun = false, submitted = false, dataReady = false;
		Configuration configuration;
		Identity identity;
		Light light;
		Constants cpuConstants{};
		uint64_t outputGeneration = 0;
		uintptr_t prefixIdentity = 0, prefixViewIdentity = 0;
		std::array<uint64_t, 4> productionDXBC{};
		uint64_t captureDXBC = 0;
		std::string sources;
		std::string diagnostic = "NotObserved";
		std::string diagnosticFacts;
		std::array<uintptr_t, MaximumBatches> predicates{};
		std::array<BOOL, MaximumBatches> predicateValues{};
		Ptr<ID3D11ComputeShader> shader;
		Ptr<ID3D11Buffer> result, parameters;
		Ptr<ID3D11UnorderedAccessView> resultOutput;
		Readback reduction;
		std::vector<Statistic> statistics;
		std::vector<Sample> samples;
		std::vector<SampleReadback> sampleReadbacks;
		std::array<Ptr<ID3D11Query>, MaximumBatches> queries;
		std::array<D3D11_QUERY_DATA_PIPELINE_STATISTICS, MaximumBatches> pipeline{};
		std::array<bool, MaximumBatches> queryReady{};
		Commands commands;
		CaptureProbes probes;
		CaptureReplay replay;
		static uintptr_t ResourceIdentity(ID3D11View* v)
		{
			if (!v) return 0;
			Ptr<ID3D11Resource> r; v->GetResource(&r); return reinterpret_cast<uintptr_t>(r.Get());
		}
		void Check(HRESULT hr, const char* operation)
		{
			lastResult = hr;
			if (FAILED(hr)) throw std::runtime_error(operation);
		}
		void Fail(const char* operation, HRESULT hr = E_FAIL)
		{
			status = Status::Error; detail = operation; lastResult = hr;
		}
		void PrepareReadback(ID3D11Device* d, Readback& r, UINT size)
		{
			D3D11_BUFFER_DESC desc{}; desc.ByteWidth = size; desc.Usage = D3D11_USAGE_STAGING; desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
			Check(d->CreateBuffer(&desc, nullptr, &r.staging), "create staging");
			Util::SetResourceName(r.staging.Get(), "GPUParticles::L4CaptureReadback");
			r.bytes.resize(size);
		}
		void CopyElement(ID3D11Device* d, ID3D11DeviceContext* c, Readback& r, ID3D11ShaderResourceView* view, UINT stride, UINT index)
		{
			if (!view) throw std::runtime_error("missing snapshot SRV");
			D3D11_SHADER_RESOURCE_VIEW_DESC vd{}; view->GetDesc(&vd);
			Ptr<ID3D11Resource> resource; view->GetResource(&resource); Ptr<ID3D11Buffer> buffer;
			Check(resource.As(&buffer), "snapshot is not buffer");
			D3D11_BUFFER_DESC bd{}; buffer->GetDesc(&bd);
			const bool extended = vd.ViewDimension == D3D11_SRV_DIMENSION_BUFFEREX;
			if (vd.ViewDimension != D3D11_SRV_DIMENSION_BUFFER && !extended)
				throw std::runtime_error("snapshot stride/index outside source SRV");
			const UINT first = extended ? vd.BufferEx.FirstElement : vd.Buffer.FirstElement;
			const UINT count = extended ? vd.BufferEx.NumElements : vd.Buffer.NumElements;
			if (!stride || bd.StructureByteStride != stride || vd.Format != DXGI_FORMAT_UNKNOWN ||
				!(bd.MiscFlags & D3D11_RESOURCE_MISC_BUFFER_STRUCTURED) || (extended && vd.BufferEx.Flags != 0) ||
				index >= count || uint64_t(first) + index >= uint64_t(bd.ByteWidth) / stride)
				throw std::runtime_error("snapshot stride/index outside source SRV");
			PrepareReadback(d, r, stride);
			const UINT start = UINT((uint64_t(first) + index) * stride);
			const D3D11_BOX box{ start, 0, 0, start + stride, 1, 1 };
			c->CopySubresourceRegion(r.staging.Get(), 0, 0, 0, 0, buffer.Get(), 0, &box); ++commands.copy;
		}
		bool Read(ID3D11DeviceContext* c, Readback& r)
		{
			if (r.ready) return true;
			D3D11_MAPPED_SUBRESOURCE mapped{};
			const HRESULT hr = c->Map(r.staging.Get(), 0, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &mapped);
			lastResult = hr;
			if (hr == DXGI_ERROR_WAS_STILL_DRAWING) return false;
			if (FAILED(hr)) { Fail("Map READ DO_NOT_WAIT failed", hr); return false; }
			std::memcpy(r.bytes.data(), mapped.pData, r.bytes.size()); c->Unmap(r.staging.Get(), 0); r.ready = true;
			return true;
		}
		void DescribeSources(const Input& input)
		{
			std::ostringstream out;
			for (size_t i = 0; i < input.identity.views.size(); ++i) {
				auto* v = input.identity.views[i]; out << "source[" << i << "] SRV=0x" << std::hex << reinterpret_cast<uintptr_t>(v) << " resource=0x" << ResourceIdentity(v) << std::dec;
				if (v) {
					D3D11_SHADER_RESOURCE_VIEW_DESC vd{}; v->GetDesc(&vd); out << " viewDimension=" << vd.ViewDimension << " format=" << vd.Format;
					Ptr<ID3D11Resource> r; v->GetResource(&r); Ptr<ID3D11Buffer> b; Ptr<ID3D11Texture3D> t; Ptr<ID3D11Texture2D> t2;
					if (SUCCEEDED(r.As(&b))) { D3D11_BUFFER_DESC d{}; b->GetDesc(&d); out << " bytes=" << d.ByteWidth << " stride=" << d.StructureByteStride << " first=" << vd.Buffer.FirstElement << " elements=" << vd.Buffer.NumElements; }
					if (SUCCEEDED(r.As(&t))) { D3D11_TEXTURE3D_DESC d{}; t->GetDesc(&d); out << " dimensions=" << d.Width << ',' << d.Height << ',' << d.Depth; }
					if (SUCCEEDED(r.As(&t2))) { D3D11_TEXTURE2D_DESC d{}; t2->GetDesc(&d); out << " dimensions=" << d.Width << ',' << d.Height << " slices=" << d.ArraySize; }
				}
				out << '\n';
			}
			sources = out.str();
		}
	public:
		/** @brief Accepts one request at a time; old completed/error evidence changes only on a new request or explicit invalidation. */
		bool Request(uint32_t frame)
		{
			if (InFlight()) return false;
			const uint32_t next = token + 1 ? token + 1 : 1;
			*this = Capture{}; token = next; requestedFrame = frame; status = Status::Pending; probes.Request(frame,token); replay.Request(frame,token); return true;
		}
		/** @brief Pure CPU status; no hidden D3D work. */
		Status GetStatus() const { return status; }
		/** @brief True only until completion/failure/timeout. */
		bool FieldInFlight() const { return status == Status::Pending || status == Status::NotReady; }
		/** @brief One request owns both original field and independent c probe completion. */
		bool InFlight() const { return FieldInFlight() || probes.InFlight() || replay.InFlight(); }
		/** @brief Immutable successfully read and validated GPU records; absent is not a zero field. */
		const std::vector<Statistic>& Statistics() const { return statistics; }
		/** @brief Bounded GPU input snapshots, associated through the actual uploaded ranges. */
		const std::vector<Sample>& Samples() const { return samples; }
		/** @brief Diagnostic command accounting, used by isolated no-request validation. */
		Commands CommandCounts() const { const auto extra=probes.Commands();const auto paired=replay.Commands();return {commands.dispatch+extra[0]+paired[0],commands.copy+extra[1]+paired[1],commands.query+paired[2],extra[2]+paired[3]}; }
		/** @brief Cancels historical evidence on an explicit lifecycle or resource change; normal per-frame publication invalidation must not call this. */
		void Invalidate(const char* why)
		{
			probes.Invalidate(); replay.Invalidate();
			if (status != Status::Idle) { status = Status::Invalidated; detail = why; dataReady = false; }
		}
		/** @brief Retires texture-bound evidence, not an unsupported request that never observed a field. */
		void InvalidateTextures()
		{
			if (status != Status::Unsupported || begun)
				Invalidate("production textures released/replaced");
		}
		/** @brief Rejects partial evidence only if this production transaction is the captured one. */
		void AbortProduction(uint32_t frame, const char* why) { if (begun && FieldInFlight() && frame == captureFrame) Invalidate(why); }
		/** @brief Called only after the real producer is ready, before its first batch. Failure never throws into production. */
		void Begin(ID3D11Device* d, ID3D11DeviceContext*, const Input& input, const Configuration& config,
			const std::vector<Range>& ranges, uint64_t generation, ID3D11ShaderResourceView* prefix, const std::array<uint64_t, 4>& dxbc) noexcept
		{
			if (!FieldInFlight() || begun) return;
			try {
				// Replay/calibration can replace scratch and only reproduce the Volume pipeline.
				// Reject before observing or allocating anything, including for pure surfaces.
				if (!input.surfaces.empty()) {
					probes.Unsupported(); replay.UnsupportedCapture(); status = Status::Unsupported;
					detail = "Volume-only capture cannot verify surface packets; no partial field reported"; return;
				}
				if (ranges.empty()) return;
				begun = true; captureFrame = input.identity.frame; identity = input.identity; light = input.light; configuration = config;
				outputGeneration = generation; productionDXBC = dxbc; prefixIdentity = ResourceIdentity(prefix); prefixViewIdentity = reinterpret_cast<uintptr_t>(prefix);
				rangeCount = static_cast<uint32_t>(ranges.size());
				eligibleSlots = ranges.back().end;
				batches = (eligibleSlots + BatchSlots - 1) / BatchSlots;
				if (batches > MaximumBatches || config.layers > 64 || config.width > 512 || config.height > 512) {
					probes.Unsupported(); replay.UnsupportedCapture(); status = Status::Unsupported; detail = "capture limit: <=8 batches, <=64 layers/cascade, <=512x512; no partial field reported"; return;
				}
				DescribeSources(input);
				shader.Attach(static_cast<ID3D11ComputeShader*>(Util::CompileShader(L"Data\\Shaders\\GPUParticles\\TransmittancePrefixCS.hlsl", { { "GPUPARTICLES_TRANSMITTANCE_CAPTURE", "1" } }, "cs_5_0", "main", &captureDXBC)));
				if (!shader) throw std::runtime_error("capture define shader compilation failed");
				Util::SetResourceName(shader.Get(), "GPUParticles::L4CaptureCS");
				const UINT bytes = (batches + 1) * config.layers * 2 * sizeof(Statistic);
				std::vector<unsigned char> zero(bytes);
				D3D11_BUFFER_DESC bd{}; bd.ByteWidth = bytes; bd.StructureByteStride = 16; bd.BindFlags = D3D11_BIND_UNORDERED_ACCESS; bd.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
				D3D11_SUBRESOURCE_DATA data{ zero.data(), 0, 0 };
				Check(d->CreateBuffer(&bd, &data, &result), "create reduction result");
				Check(d->CreateUnorderedAccessView(result.Get(), nullptr, &resultOutput), "create reduction UAV");
				Util::SetResourceName(result.Get(), "GPUParticles::L4CaptureStatistics"); Util::SetResourceName(resultOutput.Get(), "GPUParticles::L4CaptureStatisticsUAV");
				PrepareReadback(d, reduction, bytes);
				bd = {}; bd.ByteWidth = 32; bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
				Check(d->CreateBuffer(&bd, nullptr, &parameters), "create reduction parameters"); Util::SetResourceName(parameters.Get(), "GPUParticles::L4CaptureParameters");
				for (uint32_t i = 0; i < batches; ++i) {
					D3D11_QUERY_DESC q{ D3D11_QUERY_PIPELINE_STATISTICS, 0 }; Check(d->CreateQuery(&q, &queries[i]), "create draw query"); Util::SetResourceName(queries[i].Get(), "GPUParticles::L4CaptureRealDrawQuery");
				}
				status = Status::NotReady;
			} catch (const std::exception& e) { Fail(e.what(), FAILED(lastResult) ? lastResult : E_FAIL); }
			catch (...) { Fail("capture setup exception"); }
		}
		/** @brief Read-only reduction of an unbound real scratch/prefix SRV, with independent predication and complete touched-CS restoration. */
		void Reduce(ID3D11DeviceContext* c, ID3D11ShaderResourceView* field, uint32_t recordBase) noexcept
		{
			if (!FieldInFlight() || !begun || submitted || !shader) return;
			try {
				State saved(c);
				const uint32_t values[8]{ configuration.width, configuration.height, configuration.layers * 2, recordBase, token, 0, 0, 0 };
				c->UpdateSubresource(parameters.Get(), 0, nullptr, values, 0, 0);
				auto* cb = parameters.Get(); auto* u = resultOutput.Get();
				c->CSSetConstantBuffers(4, 1, &cb); c->CSSetShaderResources(0, 1, &field); c->CSSetUnorderedAccessViews(0, 1, &u, nullptr);
				c->CSSetShader(shader.Get(), nullptr, 0); c->Dispatch(configuration.layers * 2, 1, 1); ++commands.dispatch;
			} catch (...) { Fail("capture reduction exception"); }
		}
		/** @brief Snapshot actual GPU inputs immediately at the real Draw boundary; query excludes all diagnostic commands. */
		void BeforeDraw(ID3D11Device* d, ID3D11DeviceContext* c, const Input& input, const std::vector<Range>& ranges,
			ID3D11ShaderResourceView* rangeView, ID3D11Buffer* frameBuffer, const Constants& constants, uint32_t batch,
			ID3D11VertexShader* expectedVS=nullptr, ID3D11GeometryShader* expectedGS=nullptr, ID3D11PixelShader* expectedPS=nullptr) noexcept
		{
			if (!FieldInFlight() || !begun || submitted || batch >= batches) return;
			try {
				Ptr<ID3D11Predicate> predicate; c->GetPredication(&predicate, &predicateValues[batch]); predicates[batch] = reinterpret_cast<uintptr_t>(predicate.Get());
				// Verify actual real-stage bindings before using the corresponding resource snapshots.
				Ptr<ID3D11ShaderResourceView> vsParticle, vsMaterial, vsRange, psParticle, psMaterial, psMetadata;
				c->VSGetShaderResources(0, 1, &vsParticle); c->VSGetShaderResources(1, 1, &vsMaterial); c->VSGetShaderResources(4, 1, &vsRange);
				c->PSGetShaderResources(0, 1, &psParticle); c->PSGetShaderResources(1, 1, &psMaterial); c->PSGetShaderResources(2, 1, &psMetadata);
				if (vsParticle.Get() != input.identity.views[0] || psParticle != vsParticle || vsMaterial.Get() != input.identity.views[1] || psMaterial != vsMaterial ||
					psMetadata.Get() != input.identity.views[2] || vsRange.Get() != rangeView) throw std::runtime_error("actual production SRV binding mismatch");
				Ptr<ID3D11ShaderResourceView> psDensity, prepared;
				c->PSGetShaderResources(3, 1, &psDensity); c->PSGetShaderResources(16, 1, &prepared);
				if (psDensity.Get() != input.identity.views[3] || prepared.Get() != input.identity.views[4]) throw std::runtime_error("actual density/prepared binding mismatch");
				for (uint32_t i = 0; i < 4; ++i) {
					Ptr<ID3D11ShaderResourceView> texture; c->PSGetShaderResources(20 + i, 1, &texture);
					if (texture.Get() != input.identity.views[5 + i]) throw std::runtime_error("actual material texture binding mismatch");
				}
				Ptr<ID3D11Buffer> vsFrame, psFrame, csFrame;
				c->VSGetConstantBuffers(3, 1, &vsFrame); c->PSGetConstantBuffers(3, 1, &psFrame); c->CSGetConstantBuffers(3, 1, &csFrame);
				if (vsFrame.Get() != frameBuffer || psFrame.Get() != frameBuffer || csFrame.Get() != frameBuffer) throw std::runtime_error("actual production b3 binding mismatch");
				probes.BeforeDraw<State>(d,c,psDensity.Get(),batch,expectedVS,expectedGS,expectedPS);
				if(!ranges.empty()) replay.Observe(c,eligibleSlots,ranges.front().base,ranges.front().metadata,ranges.front().emitter,productionDXBC[2],productionDXBC[0],productionDXBC[1]);
				{
					State saved(c);
					for (uint32_t local = 0; local < std::min(4u, constants.batch.y) && samples.size() < MaximumSamples; ++local) {
						const uint32_t flat = constants.batch.x + local;
						uint32_t index = 0; while (index < ranges.size() && flat >= ranges[index].end) ++index;
						if (index == ranges.size()) throw std::runtime_error("snapshot flattened range missing");
						const auto& range = ranges[index]; const uint32_t first = index ? ranges[index - 1].end : 0;
						Sample sample{}; sample.batch = batch; sample.flattened = flat; sample.rangeIndex = index; sample.range = range; sample.slot = range.base + flat - first;
						sample.cpuMetadata = input.metadata.at(range.metadata); cpuConstants = constants;
						SampleReadback r;
						CopyElement(d, c, r.particle, vsParticle.Get(), sizeof(Particle), sample.slot);
						CopyElement(d, c, r.material, vsMaterial.Get(), sizeof(Material), range.emitter);
						CopyElement(d, c, r.metadata, psMetadata.Get(), sizeof(GPUParticlesVolume::Metadata), range.metadata);
						CopyElement(d, c, r.range, vsRange.Get(), sizeof(Range), index);
						PrepareReadback(d, r.constants, sizeof(Constants)); c->CopyResource(r.constants.staging.Get(), frameBuffer); ++commands.copy;
						samples.push_back(sample); sampleReadbacks.push_back(std::move(r));
					}
				}
				c->Begin(queries[batch].Get()); ++commands.query;
			} catch (const std::exception& e) { Fail(e.what(), FAILED(lastResult) ? lastResult : E_FAIL); }
			catch (...) { Fail("capture input exception"); }
		}
		/** @brief Ends only the query around the original DrawInstanced (no reduction counted). */
		void AfterDraw(ID3D11DeviceContext* c, uint32_t batch) noexcept
		{
			if (!FieldInFlight() || !begun || submitted || batch >= batches) return;
			c->End(queries[batch].Get()); ++commands.query; ++capturedBatches;
		}
		/** @brief Records scratch before the next batch can clear it. */
		void Delta(ID3D11DeviceContext* c, ID3D11ShaderResourceView* view, uint32_t batch) noexcept { Reduce(c, view, batch * configuration.layers * 2); }
		/** @brief Final complete-prefix reduction and small readback submission, never a full-field CPU copy. */
		void Finish(ID3D11DeviceContext* c, ID3D11ShaderResourceView* prefix) noexcept
		{
			if (!FieldInFlight() || !begun || submitted) return;
			if (capturedBatches != batches) { Fail("incomplete real draw batches"); return; }
			Reduce(c, prefix, batches * configuration.layers * 2);
			if (!FieldInFlight()) return;
			try { State saved(c); c->CopyResource(reduction.staging.Get(), result.Get()); ++commands.copy; submitted = true; }
			catch (...) { Fail("capture result copy exception"); }
		}
		/** @brief Last-batch-only c calibration, after original scratch/prefix statistics and prefix production. */
		void Calibrate(ID3D11Device* d, ID3D11DeviceContext* c, ID3D11ShaderResourceView* scratch) noexcept
		{
			if (begun && submitted) { probes.Calibrate<State>(d,c,scratch); replay.Replay<State>(d,c,scratch); }
		}
		/** @brief One finite nonflushing poll per subsequent frame; Map never waits. No-request path performs no D3D work. */
		void Poll(ID3D11DeviceContext* c, uint32_t frame) noexcept
		{
			probes.Poll(c,frame); replay.Poll(c,frame);
			if (!FieldInFlight() || frame == lastPoll) return;
			lastPoll = frame;
			if (uint32_t(frame - requestedFrame) > TimeoutFrames) { status = Status::Timeout; detail = "finite frame poll limit reached; statistics n/a"; return; }
			if (!c || !submitted || frame == captureFrame) return;
			try {
				for (uint32_t i = 0; i < batches; ++i) if (!queryReady[i]) {
					const HRESULT hr = c->GetData(queries[i].Get(), &pipeline[i], sizeof(pipeline[i]), D3D11_ASYNC_GETDATA_DONOTFLUSH); lastResult = hr;
					if (hr == S_FALSE) { status = Status::NotReady; return; }
					if (FAILED(hr)) { Fail("real draw GetData failed", hr); return; }
					queryReady[i] = true;
				}
				if (!Read(c, reduction)) return;
				for (size_t i = 0; i < samples.size(); ++i) {
					auto& r = sampleReadbacks[i]; auto& s = samples[i];
					if (!Read(c, r.particle) || !Read(c, r.material) || !Read(c, r.metadata) || !Read(c, r.range) || !Read(c, r.constants)) return;
					std::memcpy(&s.particle, r.particle.bytes.data(), sizeof(s.particle)); std::memcpy(&s.material, r.material.bytes.data(), sizeof(s.material));
					std::memcpy(&s.metadata, r.metadata.bytes.data(), sizeof(s.metadata)); std::memcpy(&s.constants, r.constants.bytes.data(), sizeof(s.constants));
					if (std::memcmp(&s.range, r.range.bytes.data(), sizeof(s.range)) || s.metadata.slots.z != s.range.emitter ||
						s.metadata.slots.x != s.range.base || s.metadata.slots.y < 1 || s.slot < s.metadata.slots.x || s.slot - s.metadata.slots.x >= s.metadata.slots.y) {
						Fail("GPU range/metadata association mismatch; actual PS material cannot be assumed"); return;
					}
				}
				statistics.resize(reduction.bytes.size() / sizeof(Statistic)); std::memcpy(statistics.data(), reduction.bytes.data(), reduction.bytes.size());
				bool nonzero = false, invalid = false;
				for (size_t i = 0; i < statistics.size(); ++i) {
					const auto& s = statistics[i];
					if (s.marker != 0x4c344341u || s.token != token || s.visited != configuration.width * configuration.height) { statistics.clear(); Fail("missing/invalid GPU reduction completion marker (not an empty field)"); return; }
					invalid |= s.nan || s.infinity || s.negative;
					if (i >= size_t(batches) * configuration.layers * 2) nonzero |= s.nonzero != 0;
				}
				dataReady = true;
				status = nonzero ? Status::CompletedNonzero : Status::CompletedEmpty;
				if (invalid) Fail("GPU field contains NaN/Inf/negative values");
			} catch (const std::exception& e) { Fail(e.what()); }
			catch (...) { Fail("capture poll exception"); }
		}
		/** @brief Observe the diagnostic's ACTUALLY bound t0 at its real draw, and compare exact capture-frame identities/configuration/constants. */
		void ObserveDiagnostic(ID3D11DeviceContext* c, const Field& field, Mode mode, uint32_t cascade, uint32_t layer, float travelDepth)
		{
			if (!begun || field.identity.frame != captureFrame || diagnostic != "NotObserved") return;
			Ptr<ID3D11ShaderResourceView> actual; c->PSGetShaderResources(0, 1, &actual);
			DirectX::XMFLOAT4 expectedDepth{};
			const bool validLight = ValidateLight(light, expectedDepth);
			const bool same = validLight && field.constants.configuration.x == configuration.width && field.constants.configuration.y == configuration.height &&
				field.constants.configuration.z == configuration.layers && field.constants.configuration.w == rangeCount &&
				std::memcmp(&field.constants.sourceDepth, &expectedDepth, sizeof(expectedDepth)) == 0 &&
				reinterpret_cast<uintptr_t>(actual.Get()) == prefixViewIdentity && ResourceIdentity(actual.Get()) == prefixIdentity &&
				field.configuration == configuration && field.identity == identity && field.outputGeneration == outputGeneration && field.lightGeneration == light.generation &&
				std::memcmp(field.constants.projection, light.projection, sizeof(light.projection)) == 0 && std::memcmp(field.constants.inverse, light.inverse, sizeof(light.inverse)) == 0;
			diagnostic = same ? "Same" : "Different";
			std::ostringstream out; out << "frame=" << field.identity.frame << " particle=" << field.identity.particle << " material=" << field.identity.material << " assets=" << field.identity.assets << " uploadedConfiguration=" << field.constants.configuration.x << ',' << field.constants.configuration.y << ',' << field.constants.configuration.z << ',' << field.constants.configuration.w << " sourceDepth=" << field.constants.sourceDepth.x << ',' << field.constants.sourceDepth.y << " output=" << field.outputGeneration << " light=" << field.lightGeneration << " actualSRV=0x" << std::hex << reinterpret_cast<uintptr_t>(actual.Get()) << " actualResource=0x" << ResourceIdentity(actual.Get()) << std::dec << " shape=" << field.configuration.width << ',' << field.configuration.height << ',' << field.configuration.layers << " mode=" << uint32_t(mode) << " cascade=" << cascade << " layer=" << layer << " travelDepth=" << travelDepth;
			diagnosticFacts = out.str();
		}
		/** @brief Stable ASCII evidence protocol for clipboard; absent/pending/error data never prints fabricated zeros. */
		std::string Report() const
		{
			static constexpr const char* names[]{ "Idle", "Pending", "NotReady", "Timeout", "Error", "Invalidated", "Unsupported", "CompletedEmpty", "CompletedNonzero" };
			std::ostringstream out; out << std::scientific << std::setprecision(9);
			out << "GPUParticles 1-18-0 L4CAP-20261109d DLL built " << __DATE__ << ' ' << __TIME__ << "\nstatus=" << names[uint32_t(status)] << " detail=" << detail << " HRESULT=0x" << std::hex << uint32_t(lastResult) << std::dec;
			out << '\n' << replay.Report() << probes.Report();
			if (!begun) {
				out << "\nrequest=" << token << " requestedFrame=" << requestedFrame << " captureFrame=n/a diagnosticBinding=NotObserved\nfieldStatistics=n/a inputSnapshots=n/a (no production boundary captured)\n";
				return out.str();
			}
			out << "\nHistorical one-shot sample, NOT current-frame readiness. No automatic root-cause conclusion.\nrequest=" << token << " requestedFrame=" << requestedFrame << " captureFrame=" << captureFrame << " particleGeneration=" << identity.particle << " materialGeneration=" << identity.material << " assetGeneration=" << identity.assets << " lightGeneration=" << light.generation << " outputGeneration=" << outputGeneration;
			out << "\nshape=" << configuration.width << ',' << configuration.height << ',' << configuration.layers << " cascades=2 slots=" << identity.slots << " emitters=" << identity.emitters << " metadata=" << identity.metadataCount << " textureColor=" << identity.textureColor << "\nproductionPrefixSRV=0x" << std::hex << prefixViewIdentity << " resource=0x" << prefixIdentity;
			out << "\nactual compiled DXBC FNV1a64 VS/GS/PS/Prefix="; for (auto hash : productionDXBC) out << hash << ' '; out << " CaptureDefine=" << captureDXBC << std::dec;
			out << "\ndiagnosticBinding=" << diagnostic << ' ' << diagnosticFacts << "\nPrefix execution statistics=NotProvided; reduction completion validates observed storage readback, not production dispatch execution\n";
			out << sources;
			out << "batches=" << batches << " captured=" << capturedBatches << " limit=" << MaximumBatches << " snapshots=" << samples.size() << " limit=" << MaximumSamples << " policy=first up to 4 flattened slots/batch; Truncated=" << (eligibleSlots > samples.size() ? "yes (input snapshots only)" : "no") << '\n';
			out << "CompletedEmpty/CompletedNonzero classify observed storage only, NOT proof of new frame contribution.\n";
			bool anyPredication = false;
			for (uint32_t i = 0; i < capturedBatches; ++i) {
				anyPredication |= predicates[i] != 0;
				out << "batch[" << i << "] inheritedPredication=0x" << std::hex << predicates[i] << std::dec << " comparison=" << predicateValues[i];
				if (queryReady[i]) out << " VSInvocations=" << pipeline[i].VSInvocations << " GSInvocations=" << pipeline[i].GSInvocations << " GSPrimitives=" << pipeline[i].GSPrimitives << " PSInvocations=" << pipeline[i].PSInvocations;
				else out << " pipelineStatistics=n/a";
				if (predicates[i]) out << " storageMayBeStale=yes; inherited predication: production may be skipped; observed scratch/prefix may be stale (clear/draw/dispatch are not proven executed)";
				else out << " storageMayBeStale=not flagged by observed predication";
				out << '\n';
			}
			out << "prefixStorageMayBeStale=" << (!capturedBatches ? "NotObserved" : anyPredication ? "yes; inherited predication can retain previous storage" : "not flagged by observed predication") << '\n';
			if (!dataReady) { out << "fieldStatistics=n/a inputSnapshots=n/a (no completed validated readback)\n"; return out.str(); }
			out << "units: stored=physical_tau*2^-48; physical_tau=stored*281474976710656; no epsilon/cap. Scratch rows are each batch-boundary observed scratch contents, NOT proof of new frame contribution or unique union coverage. Prefix rows are observed final stored contents, NOT proof this frame's production dispatch executed.\n";
			for (uint32_t phase = 0; phase <= batches; ++phase) for (uint32_t slice = 0; slice < configuration.layers * 2; ++slice) {
				const auto& s = statistics[size_t(phase) * configuration.layers * 2 + slice];
				out << (phase == batches ? "prefix" : "scratch") << " batch=" << phase << " cascade=" << slice / configuration.layers << " layer=" << slice % configuration.layers << " nonzero=" << s.nonzero;
				if (s.visited > s.nan + s.infinity) out << " maxStored=" << s.Maximum() << " maxPhysicalTau=" << double(s.Maximum()) / double(TauScale);
				else out << " maxStored=n/a maxPhysicalTau=n/a (no finite values)";
				out << " NaN=" << s.nan << " Inf=" << s.infinity << " negative=" << s.negative << " visited=" << s.visited << '\n';
			}
			for (const auto& s : samples) {
				const auto& p = s.particle; const auto& m = s.material;
				const bool alive = std::isfinite(p.position.x) && std::isfinite(p.position.y) && std::isfinite(p.position.z) && std::isfinite(p.life) && std::isfinite(p.maxLife) && p.life >= 0 && p.maxLife > 0 && p.life < p.maxLife && p.emitter == s.range.emitter;
				out << "GPU sample batch=" << s.batch << " flattened=" << s.flattened << " slot=" << s.slot << " rangeIndex=" << s.rangeIndex << " range(end,base,metadata,emitter)=" << s.range.end << ',' << s.range.base << ',' << s.range.metadata << ',' << s.range.emitter << " aliveGate=" << alive << " positionWS=" << p.position.x << ',' << p.position.y << ',' << p.position.z << " life/maxLife=" << p.life << '/' << p.maxLife << " size=" << p.size << " emitterIndex=" << p.emitter << '\n';
				out << "GPU material range.w=" << s.range.emitter << " metadata.slots.z=" << s.metadata.slots.z << " OpticalDepth=" << m.parameters.x << " opacity=" << m.baseOpacity.w << " colorAlphaKeys="; for (const auto& k : m.color) out << k.w << ',';
				out << " sizeKeys="; for (const auto& k : m.size) out << k.x << ',';
				out << " textures=" << m.textures.x << ',' << m.textures.y << ',' << m.textures.z << ',' << m.textures.w << '\n';
				out << "GPU metadata bytesMatchCPU=" << (std::memcmp(&s.metadata, &s.cpuMetadata, sizeof(s.metadata)) == 0) << " slots=" << s.metadata.slots.x << ',' << s.metadata.slots.y << ',' << s.metadata.slots.z << ',' << s.metadata.slots.w << " dimensions=" << s.metadata.dimensions.x << ',' << s.metadata.dimensions.y << ',' << s.metadata.dimensions.z << " atlasOffset=" << s.metadata.atlasOffset.x << ',' << s.metadata.atlasOffset.y << ',' << s.metadata.atlasOffset.z << " atlasScale=" << s.metadata.atlasScale.x << ',' << s.metadata.atlasScale.y << ',' << s.metadata.atlasScale.z << '\n';
				out << "GPU normalizedWorldToUVW="; for (size_t k = 0; k < 16; ++k) out << (&s.metadata.normalizedWorldToUVW._11)[k] << ','; out << '\n';
				for (uint32_t cascade = 0; cascade < 2; ++cascade) {
					out << "GPU projection[" << cascade << "]="; for (size_t k = 0; k < 16; ++k) out << (&s.constants.projection[cascade]._11)[k] << ',';
					out << " inverse="; for (size_t k = 0; k < 16; ++k) out << (&s.constants.inverse[cascade]._11)[k] << ',';
					const float age = p.maxLife > 0 ? p.life / p.maxLife : 0.f;
					const float t = (std::isfinite(age) ? std::clamp(age, 0.f, 1.f) : 0.f) * 3.f; const uint32_t index = std::min(uint32_t(t), 2u);
					const float length = (m.size[index].x + (m.size[index + 1].x - m.size[index].x) * (t - float(index))) * p.size;
					DirectX::XMFLOAT2 lower{1,1}, upper{0,0};
					for (uint32_t corner = 0; corner < 8; ++corner) {
						DirectX::XMFLOAT4 q; DirectX::XMStoreFloat4(&q, DirectX::XMVector4Transform(DirectX::XMVectorSet(p.position.x + (float(corner & 1) - .5f) * length, p.position.y + (float((corner >> 1) & 1) - .5f) * length, p.position.z + (float((corner >> 2) & 1) - .5f) * length, 1), DirectX::XMLoadFloat4x4(&s.constants.projection[cascade])));
						lower.x = std::min(lower.x, q.x); lower.y = std::min(lower.y, q.y); upper.x = std::max(upper.x, q.x); upper.y = std::max(upper.y, q.y);
					}
					out << " CPU-reconstructed-coverage-from-GPU-bytes L=" << length << " clampedBounds=" << std::max(0.f, lower.x) << ',' << std::max(0.f, lower.y) << ',' << std::min(1.f, upper.x) << ',' << std::min(1.f, upper.y) << '\n';
				}
			}
			return out.str();
		}
	};
}
