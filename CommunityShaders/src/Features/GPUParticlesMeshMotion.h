#pragma once

#include "GPUParticlesMeshGpu.h"
#include "GPUParticlesRibbonBindings.h"
#include "../Buffer.h"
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
    /** @brief Opaque-only persistent previous pose; mirrors MeshMotionHistory, not main ParticleData. */
    struct History
    {
        Float4 positionAndSize;
        Quaternion orientation;
        Float4 axisScale;
        UInt4 identity; // raw CS render frame, simulation frame, original emitter, valid
    };
    static_assert(sizeof(History) == 64 && offsetof(History, positionAndSize) == 0);
    static_assert(offsetof(History, orientation) == 16 && offsetof(History, axisScale) == 32 && offsetof(History, identity) == 48);

    /** @brief Original-emitter-indexed mapping; non-Opaque entries are entirely zero. */
    struct Mapping
    {
        UInt4 range; // history base, quota, main slot base, original emitter index
        UInt4 publication; // Mesh state base, Mesh generation low/high, admitted (1)
    };
    static_assert(sizeof(Mapping) == 32 && offsetof(Mapping, range) == 0 && offsetof(Mapping, publication) == 16);

    /** @brief Exact b4 publication for optional Opaque Mesh Emit; never uses particle padding. */
    struct EmitConstants
    {
        UInt4 range;
        UInt4 publication; // Mesh generation low/high, simulation frame, ready (1)
    };
    static_assert(sizeof(EmitConstants) == 32 && offsetof(EmitConstants, range) == 0 && offsetof(EmitConstants, publication) == 16);

    /** @brief Exact b0 publication for Capture; separate raw-render and simulation frame domains. */
    struct CaptureConstants
    {
        Mapping mapping;
        UInt4 publication; // Mesh generation low/high, simulation frame, main generation token
        UInt4 frame; // raw CS render frame, simulation frame, original emitter, ready (1)
    };
    static_assert(sizeof(CaptureConstants) == 64 && offsetof(CaptureConstants, mapping) == 0);
    static_assert(offsetof(CaptureConstants, publication) == 32 && offsetof(CaptureConstants, frame) == 48);

    /** @brief Only admitted Opaque quotas; retain original main/Mesh ranges and emitter identity. */
    struct MotionRange
    {
        uint32_t emitterIndex = 0, mainSlotBase = 0, stateBase = 0, quota = 0;
    };
    /** @brief One dense Opaque range, independent of transparent Mesh quotas. */
    struct Allocation
    {
        MotionRange range;
        uint32_t historyBase = 0;
    };
    /** @brief Physical ByteWidth ledger; parent additionally accounts for retired/candidate overlap. */
    struct AllocationPlan
    {
        uint32_t mainSlotCount = 0, emitterCount = 0, stateCount = 0, historyCount = 0;
        uint64_t allocatedBytes = 0;
        std::vector<Allocation> allocations;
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
    /** @brief Current capture reads t0..t3; all actual descriptors/views are validated before publication. */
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

    /** @brief Narrow Opaque history producer; caller owns admission, draw scheduling and aggregate budget. */
    class Runtime
    {
    public:
        /** @brief Checks Opaque main/state ranges and exact 64Q+32E+32O+64 bytes; empty ranges allocate zero. */
        static std::optional<AllocationPlan> CreatePlan(uint32_t mainSlotCount, uint32_t emitterCount,
            uint32_t stateCount, std::span<const MotionRange> ranges, uint64_t availableBytes, std::string& error) noexcept
        {
            try {
                auto result = CheckedPlan(mainSlotCount, emitterCount, stateCount, ranges, availableBytes);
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
                std::vector<MotionRange> ranges;
                for (const auto& allocation : requested.allocations) ranges.push_back(allocation.range);
                auto checked = CheckedPlan(requested.mainSlotCount, requested.emitterCount, requested.stateCount, ranges, availableBytes);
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

        /** @brief Publishes b4 constants for a current CPU identity without changing simulation or history. */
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
                    for (size_t index = 0; index < plan_.allocations.size(); ++index) {
                        const auto& allocation = plan_.allocations[index];
                        EmitConstants value{ { allocation.historyBase, allocation.range.quota, allocation.range.mainSlotBase, allocation.range.emitterIndex },
                            { uint32_t(meshGeneration_), uint32_t(meshGeneration_ >> 32), identity.simulationFrame, 1 } };
                        Point("upload.emit", static_cast<uint32_t>(index));
                        emitterConstants_[index]->Update(value);
                    }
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

        /** @brief After StateRuntime::BindEmitter, binds ONLY history u4 and publication b4 before optional Emit. */
        bool BindEmitter(ID3D11DeviceContext* context, uint32_t emitterIndex, Identity identity) noexcept
        {
            try {
                RequireReady(context, identity);
                const size_t dense = Find(emitterIndex);
                if (captured_[dense] && capturedFrames_[dense] == identity.csFrame)
                    throw std::invalid_argument("Opaque Emit cannot follow this emitter's same-frame capture");
                ValidateBoundMain(context);
                // Caller holds ProducerBindings over main/state/history outputs for the entire Emit scope.
                Point("bind.emit", emitterIndex);
                ID3D11Buffer* constants = emitterConstants_[dense]->CB();
                ID3D11UnorderedAccessView* output = history_->UAV();
                context->CSSetConstantBuffers(4, 1, &constants);
                context->CSSetUnorderedAccessViews(4, 1, &output, nullptr);
                return true;
            } catch (const std::exception& failure) { error_ = failure.what(); }
            catch (...) { error_ = "Opaque Mesh history Emit binding failed"; }
            ready_ = false;
            return false;
        }

        /** @brief After ALL successful Opaque surface draws, captures one emitter once; restores real CS/alias state. */
        bool CaptureEmitter(ID3D11DeviceContext* context, uint32_t emitterIndex, Identity identity) noexcept
        {
            try {
                RequireReady(context, identity);
                const size_t dense = Find(emitterIndex);
                if (captured_[dense] && capturedFrames_[dense] == identity.csFrame)
                    throw std::invalid_argument("Opaque Mesh history emitter already captured in this raw CS frame");
                ValidateInputs(inputs_);
                const auto& allocation = plan_.allocations[dense];
                CaptureConstants value{ mappingRows_[emitterIndex],
                    { uint32_t(meshGeneration_), uint32_t(meshGeneration_ >> 32), identity.simulationFrame, uint32_t(mainGeneration_) },
                    { identity.csFrame, identity.simulationFrame, emitterIndex, 1 } };
                Point("upload.capture", emitterIndex);
                captureConstants_->Update(value);
                Point("bind.capture", emitterIndex);
                GPUParticlesRibbon::ProducerBindings bindings(context, WritableResources());
                const std::array<ID3D11ShaderResourceView*, 4> inputs{ readViews_[0].get(), readViews_[1].get(), readViews_[2].get(), readViews_[3].get() };
                ID3D11Buffer* constants = captureConstants_->CB();
                ID3D11UnorderedAccessView* output = history_->UAV();
                context->CSSetShaderResources(0, 4, inputs.data());
                context->CSSetConstantBuffers(0, 1, &constants);
                context->CSSetUnorderedAccessViews(0, 1, &output, nullptr);
                context->CSSetShader(capture_.get(), nullptr, 0);
                Point("dispatch.capture", emitterIndex);
                context->Dispatch((allocation.range.quota + 63u) / 64u, 1, 1);
                // D3D11 dispatch is asynchronous/void: this records successful CPU submission,
                // not a claim to detect a later GPU/device failure without readback.
                capturedFrames_[dense] = identity.csFrame;
                captured_[dense] = true;
                return true;
            } catch (const std::exception& failure) { error_ = failure.what(); }
            catch (...) { error_ = "Opaque Mesh history capture failed"; }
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
        /** @brief True only when admitted Opaque quotas own dense history. */
        bool HasHistory() const noexcept { return !plan_.allocations.empty(); }
        /** @brief Compiled Mesh+history Emit; transparent Mesh continues to use StateRuntime::EmitShader. */
        ID3D11ComputeShader* EmitShader() const noexcept { return Ready(identity_) ? emit_.get() : nullptr; }
        /** @brief Previous history at NativeVS t16, gated by full current CPU identity via Ready. */
        ID3D11ShaderResourceView* SRV() const noexcept { return Ready(identity_) && history_ ? history_->SRV() : nullptr; }
        /** @brief Original-emitter-indexed Mapping at NativeVS t17; non-Opaque rows remain zero. */
        ID3D11ShaderResourceView* MappingSRV() const noexcept { return Ready(identity_) && mapping_ ? mapping_->SRV() : nullptr; }
        /** @brief Append to the parent's existing Emit ProducerBindings alias list, including all stages. */
        std::array<ID3D11Resource*, 1> WritableResources() const noexcept { return { historyResource_.get() }; }
        /** @brief Actual physical buffer ByteWidths including every mapping and constant buffer. */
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
        bool ready_ = false, attempted_ = false, invalidated_ = false;
        uint32_t attemptedCSFrame_ = 0;
        std::string error_;
        winrt::com_ptr<ID3D11Device> device_;
        winrt::com_ptr<ID3D11DeviceContext> context_;
        std::array<winrt::com_ptr<ID3D11Buffer>, 4> sourceBuffers_;
        std::array<winrt::com_ptr<ID3D11ShaderResourceView>, 4> readViews_;
        winrt::com_ptr<ID3D11Resource> metadataResource_;
        std::unique_ptr<StructuredBuffer> history_, mapping_;
        std::unique_ptr<ConstantBuffer> captureConstants_;
        std::vector<std::unique_ptr<ConstantBuffer>> emitterConstants_;
        winrt::com_ptr<ID3D11Resource> historyResource_;
        winrt::com_ptr<ID3D11ComputeShader> emit_, capture_;
        std::vector<Mapping> mappingRows_;
        std::vector<uint32_t> capturedFrames_;
        std::vector<bool> captured_;

        Runtime(AllocationPlan plan, Sources sources, Services services) : plan_(std::move(plan)),
            mainGeneration_(sources.mainGeneration), meshGeneration_(sources.meshGeneration), services_(services)
        {
            device_.copy_from(sources.device);
            context_.copy_from(sources.context);
        }
        void Point(const char* operation, uint32_t index) const { if (services_.checkpoint) services_.checkpoint(operation, index); }
        static AllocationPlan CheckedPlan(uint32_t mainSlots, uint32_t emitters, uint32_t states,
            std::span<const MotionRange> ranges, uint64_t availableBytes)
        {
            AllocationPlan plan;
            plan.mainSlotCount = mainSlots; plan.emitterCount = emitters; plan.stateCount = states;
            if (ranges.empty()) return plan;
            if (!mainSlots || !emitters || !states) throw std::invalid_argument("Opaque history requires main/Mesh ranges");
            std::vector<MotionRange> ordered(ranges.begin(), ranges.end());
            std::sort(ordered.begin(), ordered.end(), [](const auto& a, const auto& b) { return a.emitterIndex < b.emitterIndex; });
            uint64_t historyCount = 0;
            for (size_t index = 0; index < ordered.size(); ++index) {
                const auto& range = ordered[index];
                if (!range.quota || range.emitterIndex >= emitters || range.mainSlotBase >= mainSlots ||
                    range.quota > mainSlots - range.mainSlotBase || range.stateBase >= states || range.quota > states - range.stateBase ||
                    (index && ordered[index - 1].emitterIndex == range.emitterIndex) || range.quota > 65535u * 64u)
                    throw std::invalid_argument("Invalid/duplicate Opaque history range or capture dispatch bound");
                plan.allocations.push_back({ range, static_cast<uint32_t>(historyCount) });
                historyCount += range.quota;
                if (historyCount > UINT32_MAX) throw std::overflow_error("Opaque history count overflow");
            }
            for (bool main : { true, false }) {
                const auto base = [main](const auto& range) { return main ? range.mainSlotBase : range.stateBase; };
                std::sort(ordered.begin(), ordered.end(), [&](const auto& a, const auto& b) { return base(a) < base(b); });
                for (size_t index = 1; index < ordered.size(); ++index)
                    if (base(ordered[index]) - base(ordered[index - 1]) < ordered[index - 1].quota)
                        throw std::invalid_argument("Overlapping Opaque main/state history ranges");
            }
            constexpr uint64_t maximumElements = uint64_t{ 1 } << D3D11_REQ_BUFFER_RESOURCE_TEXEL_COUNT_2_TO_EXP;
            if (historyCount > maximumElements || emitters > maximumElements || historyCount * sizeof(History) > UINT32_MAX ||
                uint64_t(emitters) * sizeof(Mapping) > UINT32_MAX)
                throw std::overflow_error("Opaque history D3D11/integer bound exceeded");
            plan.historyCount = static_cast<uint32_t>(historyCount);
            plan.allocatedBytes = historyCount * sizeof(History) + uint64_t(emitters) * sizeof(Mapping) +
                uint64_t(plan.allocations.size()) * sizeof(EmitConstants) + sizeof(CaptureConstants);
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
                ValidateBuffer(main[index], index == 0 ? 64u : 4u, index == 2 ? plan_.emitterCount : plan_.mainSlotCount,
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
            ValidateRead(inputs.renderData, 272, plan_.emitterCount, nullptr);
            if (!metadataResource_) metadataResource_ = std::move(metadata);
        }
        void ValidateBoundMain(ID3D11DeviceContext* context) const
        {
            std::array<ID3D11UnorderedAccessView*, 4> raw{};
            std::array<winrt::com_ptr<ID3D11UnorderedAccessView>, 4> views;
            context->CSGetUnorderedAccessViews(0, 4, raw.data());
            for (size_t index = 0; index < raw.size(); ++index) views[index].attach(raw[index]);
            for (size_t index = 0; index < views.size(); ++index) {
                if (!views[index]) throw std::invalid_argument("Main/Mesh UAV must bind before Opaque history Emit");
                winrt::com_ptr<ID3D11Resource> resource; views[index]->GetResource(resource.put());
                D3D11_UNORDERED_ACCESS_VIEW_DESC desc{}; views[index]->GetDesc(&desc);
                const uint32_t count = index == 3 ? plan_.stateCount : (index == 2 ? plan_.emitterCount : plan_.mainSlotCount);
                if (resource.get() != sourceBuffers_[index].get() || desc.ViewDimension != D3D11_UAV_DIMENSION_BUFFER ||
                    desc.Format != DXGI_FORMAT_UNKNOWN || desc.Buffer.FirstElement != 0 || desc.Buffer.NumElements < count)
                    throw std::invalid_argument("Opaque history Emit main/Mesh UAV identity/range mismatch");
            }
        }
        size_t Find(uint32_t emitterIndex) const
        {
            auto found = std::lower_bound(plan_.allocations.begin(), plan_.allocations.end(), emitterIndex,
                [](const auto& allocation, uint32_t index) { return allocation.range.emitterIndex < index; });
            if (found == plan_.allocations.end() || found->range.emitterIndex != emitterIndex)
                throw std::invalid_argument("Emitter has no Opaque history allocation");
            return static_cast<size_t>(found - plan_.allocations.begin());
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
            D3D11_BUFFER_DESC desc{};
            desc.ByteWidth = plan_.historyCount * uint32_t(sizeof(History)); desc.StructureByteStride = sizeof(History);
            desc.Usage = D3D11_USAGE_DEFAULT; desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
            desc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
            history_ = std::make_unique<StructuredBuffer>(desc, plan_.historyCount, "GPUParticles::OpaqueMeshHistory");
            history_->CreateSRV(); history_->CreateUAV(); history_->UAV()->GetResource(historyResource_.put());
            Point("create.mapping", 0);
            desc.ByteWidth = plan_.emitterCount * uint32_t(sizeof(Mapping)); desc.StructureByteStride = sizeof(Mapping);
            desc.Usage = D3D11_USAGE_DYNAMIC; desc.BindFlags = D3D11_BIND_SHADER_RESOURCE; desc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
            mapping_ = std::make_unique<StructuredBuffer>(desc, plan_.emitterCount, "GPUParticles::OpaqueMeshHistoryMapping");
            mapping_->CreateSRV();
            mappingRows_.resize(plan_.emitterCount);
            capturedFrames_.resize(plan_.allocations.size()); captured_.resize(plan_.allocations.size(), false);
            for (size_t index = 0; index < plan_.allocations.size(); ++index) {
                const auto& allocation = plan_.allocations[index];
                mappingRows_[allocation.range.emitterIndex] = { { allocation.historyBase, allocation.range.quota,
                    allocation.range.mainSlotBase, allocation.range.emitterIndex }, { allocation.range.stateBase,
                    uint32_t(meshGeneration_), uint32_t(meshGeneration_ >> 32), 1 } };
                Point("create.emit", static_cast<uint32_t>(index));
                auto cb = ConstantBufferDesc<EmitConstants>(); cb.ByteWidth = sizeof(EmitConstants);
                emitterConstants_.push_back(std::make_unique<ConstantBuffer>(cb, "GPUParticles::OpaqueMeshHistoryEmitCB"));
            }
            Point("create.capture", 0);
            auto cb = ConstantBufferDesc<CaptureConstants>(); cb.ByteWidth = sizeof(CaptureConstants);
            captureConstants_ = std::make_unique<ConstantBuffer>(cb, "GPUParticles::OpaqueMeshHistoryCaptureCB");
            Point("compile.emit", 0);
            emit_.attach(static_cast<ID3D11ComputeShader*>(Util::CompileShader(L"Data\\Shaders\\GPUParticles\\EmitCS.hlsl",
                { { "GPUPARTICLES_MESH", "1" }, { "GPUPARTICLES_MESH_HISTORY", "1" } }, "cs_5_0", "main", nullptr, nullptr)));
            if (!emit_) throw std::runtime_error("Opaque Mesh history Emit shader unavailable");
            Util::SetResourceName(emit_.get(), "GPUParticles::OpaqueMeshHistoryEmitCS");
            Point("compile.capture", 0);
            capture_.attach(static_cast<ID3D11ComputeShader*>(Util::CompileShader(L"Data\\Shaders\\GPUParticles\\MeshMotionCaptureCS.hlsl",
                {}, "cs_5_0", "main", nullptr, nullptr)));
            if (!capture_) throw std::runtime_error("Opaque Mesh history Capture shader unavailable");
            Util::SetResourceName(capture_.get(), "GPUParticles::OpaqueMeshHistoryCaptureCS");
            Point("upload.mapping", 0);
            mapping_->Update(mappingRows_.data(), mappingRows_.size() * sizeof(Mapping));
            // Last fallible operation precedes the first queued GPU command. Candidate
            // failures leave no unledgered submitted resources and never mutate the old runtime.
            const UINT zero[4]{};
            context_->ClearUnorderedAccessViewUint(history_->UAV(), zero);
        }
    };
}
