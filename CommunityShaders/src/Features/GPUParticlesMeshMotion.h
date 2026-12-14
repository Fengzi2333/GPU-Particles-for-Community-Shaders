#pragma once

#include "GPUParticlesMeshGpu.h"
#include "GPUParticlesRibbonBindings.h"
#include "../Buffer.h"
#include "GPUParticlesBufferHelpers.h"
#include <algorithm>
#include <array>
#include <cstring>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace Util
{
    ID3D11DeviceChild* CompileShader(const wchar_t*, const std::vector<std::pair<const char*, const char*>>&,
        const char*, const char*, uint64_t*, std::vector<uint8_t>*);
}

namespace GPUParticlesMesh::Motion
{
    /** @brief Persistent previous pose; 1:1 SoA indexed by MeshState's stateIndex. */
    struct History
    {
        Float4 positionAndSize;
        Quaternion orientation;
        Float4 axisScale;
        UInt4 identity; // raw CS render frame, simulation frame, emitterIndex (globalInstanceId), birthToken
    };
    static_assert(sizeof(History) == 64 && offsetof(History, positionAndSize) == 0);
    static_assert(offsetof(History, orientation) == 16 && offsetof(History, axisScale) == 32 && offsetof(History, identity) == 48);

    /** @brief Matches BatchCommon.hlsli ActiveSlabChunk (8 bytes): main slot base chunk + emitterIndex. */
    struct CaptureChunk
    {
        uint32_t chunkBase = 0;
        uint32_t emitterIndex = 0;
    };
    static_assert(sizeof(CaptureChunk) == 8 && offsetof(CaptureChunk, chunkBase) == 0 && offsetof(CaptureChunk, emitterIndex) == 4);

    /** @brief Exact b0 publication for batched Capture; separate raw-render and simulation frame domains. */
    struct CaptureConstants
    {
        UInt4 publication; // Mesh generation low/high, simulation frame, main generation token
        UInt4 frame;       // raw CS render frame, simulation frame, activeChunkCount, ready (1)
    };
    static_assert(sizeof(CaptureConstants) == 32 && offsetof(CaptureConstants, publication) == 0 && offsetof(CaptureConstants, frame) == 16);

    /** @brief Physical ByteWidth ledger for 1:1 SoA Opaque history + batched capture chunks. */
    struct AllocationPlan
    {
        uint32_t mainSlotCount = 0, staticEmitterCount = 0, emitterCount = 0, stateCount = 0, historyCount = 0, maxCaptureChunks = 0;
        uint64_t allocatedBytes = 0;
    };

    /** @brief Complete CPU identity; raw CS frame is never substituted with simulation frame. */
    struct Identity
    {
        uint64_t mainGeneration = 0, meshGeneration = 0;
        uint32_t csFrame = 0, simulationFrame = 0;
        bool operator==(const Identity&) const = default;
    };

    /** @brief Exact main and Mesh state resources with full generation64 and device/context identity. */
    struct Sources
    {
        ID3D11Device* device = nullptr;
        ID3D11DeviceContext* context = nullptr;
        ID3D11Buffer* particles = nullptr;
        ID3D11Buffer* freelist = nullptr;
        ID3D11Buffer* freeCounts = nullptr;
        ID3D11Resource* meshStates = nullptr;
        uint64_t mainGeneration = 0, meshGeneration = 0;
    };

    /** @brief Batched capture reads t0..t4 (particles, states, metadata, renderData, captureChunks). */
    struct ReadInputs
    {
        ID3D11ShaderResourceView* particles = nullptr;
        ID3D11ShaderResourceView* states = nullptr;
        ID3D11ShaderResourceView* metadata = nullptr;
        ID3D11ShaderResourceView* renderData = nullptr;
        bool operator==(const ReadInputs&) const = default;
    };

    /** @brief Optional exception checkpoint for fault evidence; never replaces a D3D operation. */
    struct Services
    {
        void (*checkpoint)(const char*, uint32_t) = nullptr;
    };

    /** @brief Narrow 1:1 SoA Opaque history producer; caller owns lazy admission, draw scheduling and budget. */
    class Runtime
    {
    public:
        /** @brief Plans 1:1 SoA OpaqueMeshHistory[stateCount] + batched CaptureChunks; disabled allocates zero. */
        static std::optional<AllocationPlan> CreatePlan(bool enableHistory, uint32_t mainSlotCount, uint32_t staticEmitterCount,
            uint32_t totalEmitterRows, uint32_t totalStates, uint64_t availableBytes, std::string& error) noexcept
        {
            try {
                auto result = CheckedPlan(enableHistory, mainSlotCount, staticEmitterCount, totalEmitterRows, totalStates, availableBytes);
                error.clear();
                return result;
            } catch (const std::exception& failure) { error = failure.what(); }
            catch (...) { error = "Unknown Opaque Mesh history planning failure"; }
            return {};
        }

        /** @brief Builds a candidate transaction. No queued GPU work occurs until all fallible creation succeeds. */
        static std::unique_ptr<Runtime> Create(const AllocationPlan& requested, Sources sources,
            uint64_t availableBytes, std::string& error, Services services = {}) noexcept
        {
            try {
                const bool enableHistory = requested.historyCount > 0;
                auto checked = CheckedPlan(enableHistory, requested.mainSlotCount, requested.staticEmitterCount, requested.emitterCount, requested.stateCount, availableBytes);
                auto result = std::unique_ptr<Runtime>(new Runtime(std::move(checked), sources, services));
                if (result->HasHistory()) {
                    result->ValidateSources(sources);
                    result->BuildResources();
                }
                error.clear();
                return result;
            } catch (const std::exception& failure) { error = failure.what(); }
            catch (...) { error = "Unknown Opaque Mesh history creation failure"; }
            return {};
        }
        Runtime(const Runtime&) = delete;
        Runtime& operator=(const Runtime&) = delete;

        /** @brief Latches source SRVs and current CPU identity for this render frame. */
        bool PrepareFrame(Identity identity, ReadInputs inputs) noexcept
        {
            if (attempted_ && attemptedCSFrame_ == identity.csFrame) {
                if (Ready(identity) && identity == identity_ && inputs == inputs_) return true;
                ready_ = false;
                error_ = "Opaque Mesh history frame already failed or changed; no same-render-frame retry";
                return false;
            }
            attempted_ = true;
            attemptedCSFrame_ = identity.csFrame;
            ready_ = false;
            try {
                ValidateIdentity(identity);
                if (HasHistory()) {
                    ValidateInputs(inputs);
                    const std::array<ID3D11ShaderResourceView*, 4> raw{ inputs.particles, inputs.states, inputs.metadata, inputs.renderData };
                    for (size_t index = 0; index < raw.size(); ++index) readViews_[index].copy_from(raw[index]);
                }
                inputs_ = inputs;
                identity_ = identity;
                ready_ = true;
                error_.clear();
                return true;
            } catch (const std::exception& failure) { error_ = failure.what(); }
            catch (...) { error_ = "Opaque Mesh history publication failed"; }
            return false;
        }

        /** @brief After ALL successful Opaque surface draws, captures static + dynamic chunks in 1 Dispatch. */
        bool CaptureBatched(ID3D11DeviceContext* context, std::span<const CaptureChunk> chunks, Identity identity,
            ID3D11ShaderResourceView* currentRenderData = nullptr, ID3D11ShaderResourceView* instancePoses = nullptr) noexcept
        {
            try {
                RequireReady(context, identity);
                if (capturedFrameValid_ && capturedCSFrame_ == identity.csFrame)
                    throw std::invalid_argument("Opaque Mesh history already captured in this raw CS frame");
                if (chunks.size() > plan_.maxCaptureChunks || chunks.size() > D3D11_CS_DISPATCH_MAX_THREAD_GROUPS_PER_DIMENSION)
                    throw std::invalid_argument("Opaque Mesh history batched capture chunk count exceeds planned bound");
                if (currentRenderData && currentRenderData != inputs_.renderData) {
                    inputs_.renderData = currentRenderData;
                    readViews_[3].copy_from(currentRenderData);
                }
                ValidateInputs(inputs_);
                if (!chunks.empty()) {
                    Point("upload.chunks", static_cast<uint32_t>(chunks.size()));
                    GPUParticlesBatch::UploadDynamicStructuredBuffer<CaptureChunk>(
                        *captureChunks_, chunks, GPUParticlesBatch::DynamicTailPolicy::LeaveUninitialized);
                    CaptureConstants value{
                        { uint32_t(meshGeneration_), uint32_t(meshGeneration_ >> 32), identity.simulationFrame, uint32_t(mainGeneration_) },
                        { identity.csFrame, identity.simulationFrame, static_cast<uint32_t>(chunks.size()), 1u } };
                    Point("upload.capture", static_cast<uint32_t>(chunks.size()));
                    captureConstants_->Update(value);
                    Point("bind.capture", static_cast<uint32_t>(chunks.size()));
                    GPUParticlesRibbon::ProducerBindings bindings(context, WritableResources());
                    const std::array<ID3D11ShaderResourceView*, 6> inputs{
                        readViews_[0].get(), readViews_[1].get(), readViews_[2].get(), readViews_[3].get(), captureChunks_->srv.get(), instancePoses };
                    ID3D11Buffer* constants = captureConstants_->CB();
                    ID3D11UnorderedAccessView* output = history_->uav.get();
                    context->CSSetShaderResources(0, 6, inputs.data());
                    context->CSSetConstantBuffers(0, 1, &constants);
                    context->CSSetUnorderedAccessViews(0, 1, &output, nullptr);
                    context->CSSetShader(capture_.get(), nullptr, 0);
                    Point("dispatch.capture", static_cast<uint32_t>(chunks.size()));
                    context->Dispatch(static_cast<uint32_t>(chunks.size()), 1u, 1u);
                }
                capturedCSFrame_ = identity.csFrame;
                capturedFrameValid_ = true;
                return true;
            } catch (const std::exception& failure) { error_ = failure.what(); }
            catch (...) { error_ = "Opaque Mesh history batched capture failed"; }
            ready_ = false;
            return false;
        }

        /** @brief Strict full generations/device/context/frame admission; shader token32 is supplementary only. */
        bool Ready(Identity identity) const noexcept
        {
            return ready_ && !invalidated_ && identity == identity_ && identity.mainGeneration == mainGeneration_ &&
                identity.meshGeneration == meshGeneration_ && device_.get() == globals::d3d::device &&
                context_.get() == globals::d3d::context;
        }
        /** @brief Invalidates this allocation until replacement; normal per-frame Reset must not call it. */
        void Invalidate(const char* reason) noexcept
        {
            ready_ = false;
            invalidated_ = true;
            error_ = reason ? reason : "Opaque Mesh history invalidated";
        }
        /** @brief True only when 1:1 SoA history storage was lazily allocated. */
        bool HasHistory() const noexcept { return plan_.historyCount > 0; }
        /** @brief Previous history at NativeVS t16, gated by full current CPU identity via Ready. */
        ID3D11ShaderResourceView* SRV() const noexcept { return Ready(identity_) && history_ ? history_->srv.get() : nullptr; }
        /** @brief Writable history resource for ProducerBindings aliasing/unbind protection. */
        std::array<ID3D11Resource*, 1> WritableResources() const noexcept { return { historyResource_.get() }; }
        /** @brief Actual physical buffer ByteWidths including history, capture chunks and constant buffer. */
        uint64_t AllocatedBytes() const noexcept { return plan_.allocatedBytes; }
        /** @brief Immutable checked ranges for the parent's aggregate/candidate/retirement ledger. */
        const AllocationPlan& Plan() const noexcept { return plan_; }
        /** @brief Last failed creation/publication/binding diagnostic. */
        const std::string& LastError() const noexcept { return error_; }

    private:
        AllocationPlan plan_;
        uint64_t mainGeneration_ = 0, meshGeneration_ = 0;
        Identity identity_;
        ReadInputs inputs_;
        Services services_;
        bool ready_ = false, attempted_ = false, invalidated_ = false, capturedFrameValid_ = false;
        uint32_t attemptedCSFrame_ = 0, capturedCSFrame_ = 0;
        std::string error_;
        winrt::com_ptr<ID3D11Device> device_;
        winrt::com_ptr<ID3D11DeviceContext> context_;
        std::array<winrt::com_ptr<ID3D11Buffer>, 4> sourceBuffers_;
        std::array<winrt::com_ptr<ID3D11ShaderResourceView>, 4> readViews_;
        winrt::com_ptr<ID3D11Resource> metadataResource_;
        std::unique_ptr<Buffer> history_, captureChunks_;
        std::unique_ptr<ConstantBuffer> captureConstants_;
        winrt::com_ptr<ID3D11Resource> historyResource_;
        winrt::com_ptr<ID3D11ComputeShader> capture_;

        Runtime(AllocationPlan plan, Sources sources, Services services) : plan_(std::move(plan)),
            mainGeneration_(sources.mainGeneration), meshGeneration_(sources.meshGeneration), services_(services)
        {
            device_.copy_from(sources.device);
            context_.copy_from(sources.context);
        }
        void Point(const char* operation, uint32_t index) const { if (services_.checkpoint) services_.checkpoint(operation, index); }
        static AllocationPlan CheckedPlan(bool enableHistory, uint32_t mainSlots, uint32_t staticEmitters, uint32_t emitterRows, uint32_t totalStates, uint64_t availableBytes)
        {
            AllocationPlan plan;
            plan.mainSlotCount = mainSlots; plan.staticEmitterCount = staticEmitters; plan.emitterCount = emitterRows; plan.stateCount = totalStates;
            if (!enableHistory || totalStates == 0) return plan;
            if (!mainSlots || !staticEmitters || emitterRows < staticEmitters) throw std::invalid_argument("Opaque history requires main/Mesh ranges");
            constexpr uint64_t maximumElements = uint64_t{ 1 } << D3D11_REQ_BUFFER_RESOURCE_TEXEL_COUNT_2_TO_EXP;
            const uint64_t historyCount = totalStates;
            const uint64_t maxChunks = (historyCount + 63ull) / 64ull + emitterRows;
            if (historyCount > maximumElements || emitterRows > maximumElements ||
                historyCount * sizeof(History) > UINT32_MAX || maxChunks * sizeof(CaptureChunk) > UINT32_MAX ||
                maxChunks > D3D11_CS_DISPATCH_MAX_THREAD_GROUPS_PER_DIMENSION)
                throw std::overflow_error("Opaque history D3D11/integer bound exceeded");
            plan.historyCount = static_cast<uint32_t>(historyCount);
            plan.maxCaptureChunks = static_cast<uint32_t>(maxChunks);
            plan.allocatedBytes = historyCount * sizeof(History) + maxChunks * sizeof(CaptureChunk) + sizeof(CaptureConstants);
            if (plan.allocatedBytes > availableBytes) throw std::overflow_error("Opaque history transaction budget exceeded");
            return plan;
        }
        void ValidateIdentity(Identity identity) const
        {
            if (invalidated_ || !device_ || !context_ || device_.get() != globals::d3d::device || context_.get() != globals::d3d::context ||
                identity.mainGeneration != mainGeneration_ || identity.meshGeneration != meshGeneration_ ||
                (HasHistory() && (!mainGeneration_ || !meshGeneration_)))
                throw std::invalid_argument("Opaque history full generation64/device/context identity mismatch");
            if (FAILED(device_->GetDeviceRemovedReason())) throw std::runtime_error("Opaque history device removed");
        }
        static void ValidateBuffer(ID3D11Buffer* buffer, uint32_t stride, uint32_t count, UINT bindFlags, ID3D11Device* device)
        {
            if (!buffer) throw std::invalid_argument("Missing Opaque history source buffer");
            D3D11_BUFFER_DESC desc{}; buffer->GetDesc(&desc);
            winrt::com_ptr<ID3D11Device> owner; buffer->GetDevice(owner.put());
            if (owner.get() != device || (desc.BindFlags & bindFlags) != bindFlags ||
                !(desc.MiscFlags & D3D11_RESOURCE_MISC_BUFFER_STRUCTURED) || desc.StructureByteStride != stride ||
                uint64_t(count) * stride > desc.ByteWidth)
                throw std::invalid_argument("Opaque history source physical descriptor/device mismatch");
        }
        void ValidateSources(Sources sources)
        {
            ValidateIdentity({ mainGeneration_, meshGeneration_, 0, 0 });
            winrt::com_ptr<ID3D11Device> owner; context_->GetDevice(owner.put());
            if (owner.get() != device_.get() || context_->GetType() != D3D11_DEVICE_CONTEXT_IMMEDIATE)
                throw std::invalid_argument("Opaque history requires its exact immediate device context");
            const std::array<ID3D11Buffer*, 3> main{ sources.particles, sources.freelist, sources.freeCounts };
            for (size_t index = 0; index < main.size(); ++index) {
                ValidateBuffer(main[index], index == 0 ? 64u : 4u, index == 2 ? plan_.staticEmitterCount : plan_.mainSlotCount,
                    D3D11_BIND_UNORDERED_ACCESS | (index == 0 ? D3D11_BIND_SHADER_RESOURCE : 0u), device_.get());
                sourceBuffers_[index].copy_from(main[index]);
            }
            if (!sources.meshStates) throw std::invalid_argument("Missing exact Mesh state resource");
            DX::ThrowIfFailed(sources.meshStates->QueryInterface(__uuidof(ID3D11Buffer), sourceBuffers_[3].put_void()));
            ValidateBuffer(sourceBuffers_[3].get(), sizeof(State), plan_.stateCount,
                D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS, device_.get());
        }
        winrt::com_ptr<ID3D11Resource> ValidateRead(ID3D11ShaderResourceView* view, uint32_t stride, uint32_t count, ID3D11Resource* expected) const
        {
            if (!view) throw std::invalid_argument("Missing Opaque capture source SRV");
            D3D11_SHADER_RESOURCE_VIEW_DESC desc{}; view->GetDesc(&desc);
            if ((desc.ViewDimension != D3D11_SRV_DIMENSION_BUFFER && desc.ViewDimension != D3D11_SRV_DIMENSION_BUFFEREX) ||
                desc.Format != DXGI_FORMAT_UNKNOWN || desc.Buffer.FirstElement != 0 || desc.Buffer.NumElements < count)
                throw std::invalid_argument("Opaque capture SRV view range/format invalid");
            winrt::com_ptr<ID3D11Resource> resource; view->GetResource(resource.put());
            auto buffer = resource.as<ID3D11Buffer>();
            ValidateBuffer(buffer.get(), stride, count, D3D11_BIND_SHADER_RESOURCE, device_.get());
            if (expected && resource.get() != expected) throw std::invalid_argument("Opaque capture resource identity mismatch");
            return resource;
        }
        void ValidateInputs(ReadInputs inputs)
        {
            ValidateRead(inputs.particles, 64, plan_.mainSlotCount, sourceBuffers_[0].get());
            ValidateRead(inputs.states, sizeof(State), plan_.stateCount, sourceBuffers_[3].get());
            auto metadata = ValidateRead(inputs.metadata, sizeof(EmitterGpu), plan_.emitterCount, metadataResource_.get());
            ValidateRead(inputs.renderData, 272, plan_.staticEmitterCount, nullptr);
            if (!metadataResource_) metadataResource_ = std::move(metadata);
        }
        void RequireReady(ID3D11DeviceContext* context, Identity identity) const
        {
            ValidateIdentity(identity);
            if (!Ready(identity) || context != context_.get() || !HasHistory())
                throw std::invalid_argument("Opaque history frame/context is not ready");
        }
        void BuildResources()
        {
            Point("create.history", 0);
            history_ = GPUParticlesBatch::CreateStructuredResourceBuffer<History, std::unique_ptr<Buffer>>(
                plan_.historyCount, true, true, false, "GPUParticles::OpaqueMeshHistory");
            historyResource_.copy_from(history_->resource.get());
            Point("create.chunks", 0);
            captureChunks_ = GPUParticlesBatch::CreateStructuredResourceBuffer<CaptureChunk, std::unique_ptr<Buffer>>(
                plan_.maxCaptureChunks, true, false, true, "GPUParticles::OpaqueMeshHistoryCaptureChunks");
            Point("create.capture", 0);
            auto cb = ConstantBufferDesc<CaptureConstants>(); cb.ByteWidth = sizeof(CaptureConstants);
            captureConstants_ = std::make_unique<ConstantBuffer>(cb, "GPUParticles::OpaqueMeshHistoryCaptureCB");
            Point("compile.capture", 0);
            capture_.attach(static_cast<ID3D11ComputeShader*>(Util::CompileShader(L"Data\\Shaders\\GPUParticles\\MeshMotionCaptureCS.hlsl",
                {}, "cs_5_0", "main", nullptr, nullptr)));
            if (!capture_) throw std::runtime_error("Opaque Mesh history Capture shader unavailable");
            Util::SetResourceName(capture_.get(), "GPUParticles::OpaqueMeshHistoryCaptureCS");
            const UINT zero[4]{};
            globals::d3d::context->ClearUnorderedAccessViewUint(history_->uav.get(), zero);
        }
    };
}
