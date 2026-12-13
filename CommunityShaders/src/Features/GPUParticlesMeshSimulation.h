#pragma once

#include "GPUParticlesMeshGpu.h"
#include "GPUParticlesRibbonBindings.h"
#include <algorithm>
#include <array>
#include <cstring>
#include <limits>
#include <memory>
#include <span>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>
#include "../Buffer.h"
#include "GPUParticlesBufferHelpers.h"

// Same public utility signature; avoid pulling game-only Utils/D3D.h into the
// independently testable scheduling layer. Buffer.h already declares SetResourceName.
namespace Util
{
    ID3D11DeviceChild* CompileShader(const wchar_t*, const std::vector<std::pair<const char*, const char*>>&,
        const char*, const char*, uint64_t*, std::vector<uint8_t>*);
}

namespace GPUParticlesMesh
{
    /** @brief Main-pool partition admitted as Mesh; indices retain their original emitter identity. */
    struct SimulationRange
    {
        uint32_t emitterIndex = 0, slotBase = 0, quota = 0;
    };

    /** @brief One dense sidecar allocation, without changing any established main-pool layout. */
    struct SimulationAllocation
    {
        SimulationRange main;
        uint32_t auxiliaryBase = 0;
    };

    /** @brief Checked nominal GPU bytes; caller adds other features and old/new overlap to its ledger. */
    struct SimulationPlan
    {
        uint32_t mainSlotCount = 0, emitterCount = 0, stateCount = 0;
        uint32_t dynamicStateBase = 0, dynamicStateCount = 0, totalEmitterRows = 0;
        uint64_t allocatedBytes = 0;
        std::vector<SimulationAllocation> allocations;
    };

    /** @brief Exact resources of the matched freshly rebuilt main pool, not just a truncated token. */
    struct SimulationMainPool
    {
        ID3D11Buffer* particles = nullptr;
        ID3D11Buffer* freelist = nullptr;
        ID3D11Buffer* freeCounts = nullptr;
        uint64_t generation = 0;
    };

    /** @brief Optional diagnostic/fault checkpoint; null in normal use. Never replaces D3D operations. */
    struct SimulationServices
    {
        void (*checkpoint)(const char* operation, uint32_t index) = nullptr;
    };

    /** @brief Transactional Mesh-only state producer. No node resolution or main update scheduling is owned here. */
    class StateRuntime
    {
    public:
        /** @brief Validates main ranges and computes 48Q + 208E + 208M + 16; empty Mesh allocates zero. */
        static SimulationPlan CreatePlan(uint32_t mainSlotCount, uint32_t emitterCount,
            std::span<const SimulationRange> ranges, uint64_t availableBytes,
            uint32_t dynamicStateSlots = 0, uint32_t dynamicEmitterSlots = 0)
        {
            SimulationPlan plan;
            plan.mainSlotCount = mainSlotCount;
            plan.emitterCount = emitterCount;
            plan.totalEmitterRows = emitterCount + dynamicEmitterSlots;
            if (ranges.empty() && dynamicStateSlots == 0) return plan;
            if (!mainSlotCount || !emitterCount) throw std::invalid_argument("Mesh ranges require a main pool");
            std::vector<SimulationRange> ordered(ranges.begin(), ranges.end());
            std::sort(ordered.begin(), ordered.end(), [](const auto& a, const auto& b) { return a.emitterIndex < b.emitterIndex; });
            uint64_t count = 0;
            for (size_t index = 0; index < ordered.size(); ++index) {
                const auto& range = ordered[index];
                if (!range.quota || range.emitterIndex >= emitterCount || range.slotBase >= mainSlotCount ||
                    range.quota > mainSlotCount - range.slotBase ||
                    (index && ordered[index - 1].emitterIndex == range.emitterIndex))
                    throw std::invalid_argument("Invalid or duplicate Mesh main range");
                plan.allocations.push_back({ range, static_cast<uint32_t>(count) });
                count += range.quota;
                if (count > UINT32_MAX) throw std::overflow_error("Mesh state count overflow");
            }
            std::sort(ordered.begin(), ordered.end(), [](const auto& a, const auto& b) { return a.slotBase < b.slotBase; });
            for (size_t index = 1; index < ordered.size(); ++index)
                if (ordered[index].slotBase - ordered[index - 1].slotBase < ordered[index - 1].quota)
                    throw std::invalid_argument("Overlapping Mesh main ranges");
            const uint64_t totalStates = count + dynamicStateSlots;
            const uint64_t totalEmitters = uint64_t(emitterCount) + dynamicEmitterSlots;
            constexpr uint64_t maximumElements = uint64_t{ 1 } << D3D11_REQ_BUFFER_RESOURCE_TEXEL_COUNT_2_TO_EXP;
            if (totalStates > maximumElements || totalEmitters > maximumElements ||
                totalStates * sizeof(State) > UINT32_MAX || totalEmitters * sizeof(EmitterGpu) > UINT32_MAX)
                throw std::overflow_error("Mesh structured buffer device/integer bound");
            plan.stateCount = static_cast<uint32_t>(count);
            plan.dynamicStateBase = static_cast<uint32_t>(count);
            plan.dynamicStateCount = dynamicStateSlots;
            plan.totalEmitterRows = static_cast<uint32_t>(totalEmitters);
            plan.allocatedBytes = totalStates * sizeof(State) + totalEmitters * sizeof(EmitterGpu) +
                uint64_t(plan.allocations.size()) * sizeof(EmitterGpu) + sizeof(UInt4);
            if (plan.allocatedBytes > availableBytes) throw std::overflow_error("Mesh state transaction budget exceeded");
            return plan;
        }

        /** @brief Builds a candidate only for a matched rebuilt pool. Failure never mutates previous. */
        static std::unique_ptr<StateRuntime> Create(const SimulationPlan& requested, SimulationMainPool main,
            uint64_t meshResourceGeneration, uint64_t availableBytes, bool matchedMainPoolRebuild,
            const StateRuntime* previous, std::string& error, SimulationServices services = {}) noexcept
        {
            try {
                std::vector<SimulationRange> ranges;
                for (const auto& allocation : requested.allocations) ranges.push_back(allocation.main);
                const uint32_t dynamicEmitters = requested.totalEmitterRows > requested.emitterCount
                    ? requested.totalEmitterRows - requested.emitterCount : 0u;
                auto checked = CreatePlan(requested.mainSlotCount, requested.emitterCount, ranges, availableBytes,
                    requested.dynamicStateCount, dynamicEmitters);
                if (!main.generation) throw std::invalid_argument("Main generation64 must be nonzero");
                if (((!checked.allocations.empty() || checked.dynamicStateCount > 0) || (previous && previous->HasMesh())) &&
                    (!matchedMainPoolRebuild || (previous && previous->mainGeneration_ == main.generation)))
                    throw std::invalid_argument("Mesh state creation requires matchedMainPoolRebuild with a new main generation64");
                auto result = std::unique_ptr<StateRuntime>(new StateRuntime(std::move(checked), main.generation, meshResourceGeneration, services));
                if (!result->HasMesh()) { error.clear(); return result; }
                if (!meshResourceGeneration || (previous && previous->meshGeneration_ == meshResourceGeneration))
                    throw std::invalid_argument("Mesh resource generation64 must be fresh and nonzero");
                result->ValidateMain(main);
                result->BuildResources();
                error.clear();
                return result;
            } catch (const std::exception& failure) { error = failure.what(); }
            catch (...) { error = "Unknown Mesh state resource/shader transaction failure"; }
            return {};
        }

        StateRuntime(const StateRuntime&) = delete;
        StateRuntime& operator=(const StateRuntime&) = delete;

        /** @brief Uploads every emitter CB/SRV plus publication once, before any BindEmitter is legal. */
        bool PrepareFrame(const std::vector<EmitterGpu>& metadata, uint64_t currentMainGeneration, uint32_t frame) noexcept
        {
            if (attempted_ && attemptedFrame_ == frame) {
                if (Ready(currentMainGeneration, frame) && metadata.size() == uploadedMetadata_.size() &&
                    (metadata.empty() || std::memcmp(metadata.data(), uploadedMetadata_.data(), metadata.size() * sizeof(EmitterGpu)) == 0))
                    return true;
                ready_ = false;
                error_ = "Mesh frame already failed or changed after publication; no same-frame retry";
                return false;
            }
            attempted_ = true;
            attemptedFrame_ = frame;
            ready_ = false;
            try {
                ValidateDevice();
                if (needsMatchedMainPoolRebuild_ || currentMainGeneration != mainGeneration_)
                    throw std::invalid_argument("Mesh/main generation64 mismatch; needs matchedMainPoolRebuild");
                if (metadata.size() != std::max(plan_.emitterCount, plan_.totalEmitterRows)) throw std::invalid_argument("Mesh metadata row count mismatch");
                if (!HasMesh()) {
                    uploadedMetadata_ = metadata;
                    frame_ = frame;
                    ready_ = true;
                    error_.clear();
                    return true;
                }
                const UInt4 publication{ static_cast<uint32_t>(meshGeneration_), static_cast<uint32_t>(meshGeneration_ >> 32),
                    frame, static_cast<uint32_t>(mainGeneration_) };
                std::vector<bool> admitted(plan_.emitterCount, false);
                for (const auto& allocation : plan_.allocations) {
                    const auto& row = metadata[allocation.main.emitterIndex];
                    if (row.mode.x > 2 || row.mode.y > 1 || row.mode.z > 1 || row.mode.w != 1 ||
                        row.states.x != allocation.auxiliaryBase || row.states.y != allocation.main.quota ||
                        row.states.z != allocation.main.slotBase || row.states.w != allocation.main.emitterIndex ||
                        std::memcmp(&row.publication, &publication, sizeof(publication)) != 0 || !FiniteRow(row))
                        throw std::invalid_argument("Invalid Mesh metadata range/orientation/publication");
                    admitted[allocation.main.emitterIndex] = true;
                }
                for (size_t index = 0; index < plan_.emitterCount; ++index)
                    if (!admitted[index] && metadata[index].mode.w != 0)
                        throw std::invalid_argument("Non-Mesh metadata row enabled");
                for (size_t index = plan_.emitterCount; index < metadata.size(); ++index) {
                    const auto& row = metadata[index];
                    if (row.mode.w == 0)
                        continue;
                    if (row.mode.x > 2 || row.mode.y > 1 || row.mode.z > 1 || row.mode.w != 1 ||
                        row.states.w != index || row.states.y == 0 ||
                        row.states.x < plan_.dynamicStateBase ||
                        row.states.y > (plan_.dynamicStateBase + plan_.dynamicStateCount - row.states.x) ||
                        std::memcmp(&row.publication, &publication, sizeof(publication)) != 0 || !FiniteRow(row))
                        throw std::invalid_argument("Invalid dynamic Mesh metadata range/orientation/publication");
                }
                // Retain the candidate CPU snapshot before any Map: allocation failure
                // cannot leave a partially uploaded frame marked ready.
                std::vector<EmitterGpu> candidate(metadata);
                for (size_t index = 0; index < plan_.allocations.size(); ++index) {
                    Point("upload.emitter", static_cast<uint32_t>(index));
                    emitterConstants_[index]->Update(candidate[plan_.allocations[index].main.emitterIndex]);
                }
                Point("upload.metadata", 0);
                GPUParticlesBatch::UploadDynamicStructuredBuffer<EmitterGpu>(
                    *metadata_, std::span<const EmitterGpu>(candidate), GPUParticlesBatch::DynamicTailPolicy::ZeroUnused);
                Point("upload.publication", 0);
                publication_->Update(publication);
                uploadedMetadata_ = std::move(candidate);
                frame_ = frame;
                ready_ = true;
                error_.clear();
                return true;
            } catch (const std::exception& failure) { error_ = failure.what(); }
            catch (...) { error_ = "Mesh frame upload failed; entire frame unavailable"; }
            return false;
        }

        /** @brief Validates complete CPU identity and actual bound main resources, then binds b2/b3/u3 only. */
        bool BindEmitter(ID3D11DeviceContext* context, uint32_t emitterIndex, uint64_t currentMainGeneration, uint32_t frame) noexcept
        {
            try {
                ValidateDevice();
                if (!context || context != globals::d3d::context || !Ready(currentMainGeneration, frame))
                    throw std::invalid_argument("Mesh frame is not prepared for this context/main generation64");
                auto found = std::lower_bound(plan_.allocations.begin(), plan_.allocations.end(), emitterIndex,
                    [](const auto& allocation, uint32_t index) { return allocation.main.emitterIndex < index; });
                if (found == plan_.allocations.end() || found->main.emitterIndex != emitterIndex)
                    throw std::invalid_argument("Emitter has no Mesh sidecar allocation");
                ValidateBoundMain(context);
                // Parent must hold GPUParticlesRibbon::ProducerBindings for the entire
                // Emit/Sim scope, including these writes and any all-stage SRV aliases.
                const size_t dense = static_cast<size_t>(found - plan_.allocations.begin());
                ID3D11Buffer* constants[]{ emitterConstants_[dense]->CB(), publication_->CB() };
                ID3D11UnorderedAccessView* output = states_->uav.get();
                context->CSSetConstantBuffers(2, 2, constants);
                context->CSSetUnorderedAccessViews(3, 1, &output, nullptr);
                return true;
            } catch (const std::exception& failure) { error_ = failure.what(); }
            catch (...) { error_ = "Mesh emitter binding failed"; }
            ready_ = false;
            return false;
        }

        bool BindDynamicEmitter(ID3D11DeviceContext* context, const EmitterGpu& row, uint64_t currentMainGeneration, uint32_t frame) noexcept
        {
            try {
                ValidateDevice();
                if (!context || context != globals::d3d::context || !Ready(currentMainGeneration, frame))
                    throw std::invalid_argument("Mesh frame is not prepared for this context/main generation64");
                if (!FiniteRow(row))
                    throw std::invalid_argument("Dynamic Mesh emitter metadata is non-finite");
                ValidateBoundMain(context);
                if (!dynamicEmitterConstant_)
                    dynamicEmitterConstant_ = std::make_unique<ConstantBuffer>(ConstantBufferDesc<EmitterGpu>(), "GPUParticles::MeshDynamicEmitterCB");
                dynamicEmitterConstant_->Update(row);
                ID3D11Buffer* constants[]{ dynamicEmitterConstant_->CB(), publication_->CB() };
                ID3D11UnorderedAccessView* output = states_->uav.get();
                context->CSSetConstantBuffers(2, 2, constants);
                context->CSSetUnorderedAccessViews(3, 1, &output, nullptr);
                return true;
            } catch (const std::exception& failure) { error_ = failure.what(); }
            catch (...) { error_ = "Dynamic Mesh emitter binding failed"; }
            ready_ = false;
            return false;
        }

        /** @brief Marks device/shader loss; existing live states are never silently recreated empty. */
        void Invalidate(const char* reason) noexcept
        {
            ready_ = false;
            needsMatchedMainPoolRebuild_ = true;
            error_ = reason ? reason : "Mesh invalidation requires matchedMainPoolRebuild";
        }

        /** @brief Reports whether this exact main generation64 and frame have a complete upload. */
        bool Ready(uint64_t mainGeneration, uint32_t frame) const noexcept
        {
            return ready_ && !needsMatchedMainPoolRebuild_ && globals::d3d::device == device_.get() &&
                mainGeneration == mainGeneration_ && frame == frame_;
        }
        /** @brief True when static or dynamic Mesh slots own state storage. */
        bool HasMesh() const noexcept { return !plan_.allocations.empty() || plan_.dynamicStateCount > 0; }
        /** @brief Whether restoring this object would require rebuilding its matched main pool. */
        bool NeedsMatchedMainPoolRebuild() const noexcept { return needsMatchedMainPoolRebuild_; }
        /** @brief Main generation64 paired with this sidecar for its entire lifetime. */
        uint64_t MainGeneration() const noexcept { return mainGeneration_; }
        /** @brief Full Mesh resource generation64, never replaced with the token32. */
        uint64_t ResourceGeneration() const noexcept { return meshGeneration_; }
        /** @brief Nominal resident bytes; transaction overlap remains the parent's accounting responsibility. */
        uint64_t AllocatedBytes() const noexcept { return plan_.allocatedBytes; }
        /** @brief Dense state base for an original emitter index, or UINT32_MAX when not Mesh. */
        uint32_t StateBase(uint32_t emitterIndex) const noexcept
        {
            for (const auto& allocation : plan_.allocations)
                if (allocation.main.emitterIndex == emitterIndex) return allocation.auxiliaryBase;
            return UINT32_MAX;
        }
        /** @brief Immutable checked plan used by metadata authors and the parent budget ledger. */
        const SimulationPlan& Plan() const noexcept { return plan_; }
        /** @brief Compiled optional variant, created once per resource transaction, not every Reset. */
        ID3D11ComputeShader* EmitShader() const noexcept { return Ready(mainGeneration_, frame_) ? emit_.get() : nullptr; }
        /** @brief Compiled optional simulation variant, with the same lifecycle as the Emit shader. */
        ID3D11ComputeShader* SimShader() const noexcept { return Ready(mainGeneration_, frame_) ? simulate_.get() : nullptr; }
        /** @brief Ready-frame state SRV; a failed frame cannot consume stale state through this accessor. */
        ID3D11ShaderResourceView* StateSRV() const noexcept { return Ready(mainGeneration_, frame_) && states_ ? states_->srv.get() : nullptr; }
        /** @brief Ready-frame state UAV for batched dynamic Mesh compute passes. */
        ID3D11UnorderedAccessView* StateUAV() const noexcept { return Ready(mainGeneration_, frame_) && states_ ? states_->uav.get() : nullptr; }
        /** @brief Ready-frame publication CB for batched dynamic Mesh compute passes. */
        ID3D11Buffer* PublicationCB() const noexcept { return Ready(mainGeneration_, frame_) && publication_ ? publication_->CB() : nullptr; }
        /** @brief Ready-frame original-emitter-indexed metadata SRV, DYNAMIC + CPU_WRITE. */
        ID3D11ShaderResourceView* MetaSRV() const noexcept { return Ready(mainGeneration_, frame_) && metadata_ ? metadata_->srv.get() : nullptr; }
        /** @brief Writable resource to append to the parent's ProducerBindings output alias list. */
        std::array<ID3D11Resource*, 1> WritableResources() const noexcept { return { stateResource_.get() }; }
        /** @brief Last transaction/frame/binding diagnostic. */
        const std::string& LastError() const noexcept { return error_; }

    private:
        SimulationPlan plan_;
        uint64_t mainGeneration_ = 0, meshGeneration_ = 0;
        uint32_t frame_ = 0, attemptedFrame_ = 0;
        bool attempted_ = false, ready_ = false, needsMatchedMainPoolRebuild_ = false;
        SimulationServices services_;
        std::string error_;
        winrt::com_ptr<ID3D11Device> device_;
        std::array<winrt::com_ptr<ID3D11Buffer>, 3> mainBuffers_;
        std::unique_ptr<Buffer> states_, metadata_;
        std::vector<std::unique_ptr<ConstantBuffer>> emitterConstants_;
        std::unique_ptr<ConstantBuffer> dynamicEmitterConstant_;
        std::unique_ptr<ConstantBuffer> publication_;
        winrt::com_ptr<ID3D11Resource> stateResource_;
        winrt::com_ptr<ID3D11ComputeShader> emit_, simulate_;
        std::vector<EmitterGpu> uploadedMetadata_;

        StateRuntime(SimulationPlan plan, uint64_t mainGeneration, uint64_t meshGeneration, SimulationServices services) :
            plan_(std::move(plan)), mainGeneration_(mainGeneration), meshGeneration_(meshGeneration), services_(services)
        {
            device_.copy_from(globals::d3d::device);
        }
        void Point(const char* operation, uint32_t index) const { if (services_.checkpoint) services_.checkpoint(operation, index); }
        void ValidateDevice()
        {
            if (!globals::d3d::device || !globals::d3d::context || globals::d3d::device != device_.get()) {
                needsMatchedMainPoolRebuild_ = true;
                throw std::runtime_error("Mesh device changed; needs matchedMainPoolRebuild");
            }
            winrt::com_ptr<ID3D11Device> contextDevice;
            globals::d3d::context->GetDevice(contextDevice.put());
            if (contextDevice.get() != device_.get()) {
                needsMatchedMainPoolRebuild_ = true;
                throw std::runtime_error("Mesh context device mismatch; needs matchedMainPoolRebuild");
            }
        }
        static void ValidateBuffer(ID3D11Buffer* buffer, uint32_t stride, uint32_t count, ID3D11Device* device)
        {
            if (!buffer) throw std::invalid_argument("Missing matched Mesh main resource");
            D3D11_BUFFER_DESC desc{};
            buffer->GetDesc(&desc);
            winrt::com_ptr<ID3D11Device> owner;
            buffer->GetDevice(owner.put());
            if (owner.get() != device || !(desc.BindFlags & D3D11_BIND_UNORDERED_ACCESS) ||
                !(desc.MiscFlags & D3D11_RESOURCE_MISC_BUFFER_STRUCTURED) || desc.StructureByteStride != stride ||
                uint64_t(count) * stride > desc.ByteWidth)
                throw std::invalid_argument("Matched Mesh main buffer identity/stride/capacity invalid");
        }
        void ValidateMain(SimulationMainPool main)
        {
            ValidateDevice();
            const std::array<ID3D11Buffer*, 3> buffers{ main.particles, main.freelist, main.freeCounts };
            for (size_t index = 0; index < buffers.size(); ++index) {
                ValidateBuffer(buffers[index], index == 0 ? 64u : 4u, index == 2 ? plan_.emitterCount : plan_.mainSlotCount, device_.get());
                mainBuffers_[index].copy_from(buffers[index]);
            }
        }
        void ValidateBoundMain(ID3D11DeviceContext* context)
        {
            std::array<winrt::com_ptr<ID3D11UnorderedAccessView>, 3> views;
            std::array<ID3D11UnorderedAccessView*, 3> raw{};
            context->CSGetUnorderedAccessViews(0, 3, raw.data());
            for (size_t index = 0; index < views.size(); ++index) views[index].attach(raw[index]);
            for (size_t index = 0; index < views.size(); ++index) {
                if (!views[index]) throw std::invalid_argument("Matched main UAV not bound before Mesh BindEmitter");
                winrt::com_ptr<ID3D11Resource> resource;
                views[index]->GetResource(resource.put());
                if (resource.get() != mainBuffers_[index].get()) throw std::invalid_argument("Bound main UAV belongs to another main pool");
                D3D11_UNORDERED_ACCESS_VIEW_DESC desc{};
                views[index]->GetDesc(&desc);
                const uint32_t required = index == 2 ? plan_.emitterCount : plan_.mainSlotCount;
                if (desc.ViewDimension != D3D11_UAV_DIMENSION_BUFFER || desc.Buffer.FirstElement != 0 || desc.Buffer.NumElements < required)
                    throw std::invalid_argument("Bound main UAV view range cannot cover the matched pool");
            }
        }
        static bool FiniteRow(const EmitterGpu& row)
        {
            const auto finite = [](Float4 value) { return std::isfinite(value.x) && std::isfinite(value.y) && std::isfinite(value.z) && std::isfinite(value.w); };
            const auto quaternion = [](Quaternion value) {
                const double magnitude = std::max({ std::abs(double(value.x)), std::abs(double(value.y)), std::abs(double(value.z)), std::abs(double(value.w)) });
                return std::isfinite(value.x) && std::isfinite(value.y) && std::isfinite(value.z) && std::isfinite(value.w) && magnitude > 1e-20;
            };
            return finite(row.axisScale) && quaternion(row.orientationOffset) && quaternion(row.frameOrientation) &&
                finite(row.initialAngles) && finite(row.randomAnglesMin) && finite(row.randomAnglesMax) &&
                finite(row.angularVelocityMin) && finite(row.angularVelocityMax) && finite(row.velocity) && row.velocity.x > 0 &&
                row.randomAnglesMin.x <= row.randomAnglesMax.x && row.randomAnglesMin.y <= row.randomAnglesMax.y && row.randomAnglesMin.z <= row.randomAnglesMax.z &&
                row.angularVelocityMin.x <= row.angularVelocityMax.x && row.angularVelocityMin.y <= row.angularVelocityMax.y && row.angularVelocityMin.z <= row.angularVelocityMax.z;
        }
        void BuildResources()
        {
            Point("create.states", 0);
            const uint32_t totalStates = plan_.stateCount + plan_.dynamicStateCount;
            states_ = GPUParticlesBatch::CreateStructuredResourceBuffer<State, std::unique_ptr<Buffer>>(
                totalStates, true, true, false, "GPUParticles::MeshStates");
            stateResource_.copy_from(states_->resource.get());
            Point("create.metadata", 0);
            const uint32_t totalMetadataRows = std::max(plan_.emitterCount, plan_.totalEmitterRows);
            metadata_ = GPUParticlesBatch::CreateStructuredResourceBuffer<EmitterGpu, std::unique_ptr<Buffer>>(
                totalMetadataRows, true, false, true, "GPUParticles::MeshMetadata");
            for (size_t index = 0; index < plan_.allocations.size(); ++index) {
                Point("create.emitter", static_cast<uint32_t>(index));
                emitterConstants_.push_back(std::make_unique<ConstantBuffer>(ConstantBufferDesc<EmitterGpu>(), "GPUParticles::MeshEmitterCB"));
            }
            Point("create.publication", 0);
            auto publicationDesc = ConstantBufferDesc<UInt4>();
            // D3D11 permits 16-byte CBs. Do not inherit Buffer.h's optional 64-byte
            // allocation rounding and then under-report actual GPU bytes as sixteen.
            publicationDesc.ByteWidth = sizeof(UInt4);
            publication_ = std::make_unique<ConstantBuffer>(publicationDesc, "GPUParticles::MeshExpectedPublicationCB");
            const std::vector<std::pair<const char*, const char*>> defines{ { "GPUPARTICLES_MESH", "1" } };
            Point("compile.emit", 0);
            emit_.attach(static_cast<ID3D11ComputeShader*>(Util::CompileShader(L"Data\\Shaders\\GPUParticles\\EmitCS.hlsl", defines, "cs_5_0", "main", nullptr, nullptr)));
            if (!emit_) throw std::runtime_error("Mesh Emit shader unavailable; matched main pool must not use this candidate");
            Util::SetResourceName(emit_.get(), "GPUParticles::MeshEmitCS");
            Point("compile.simulate", 0);
            simulate_.attach(static_cast<ID3D11ComputeShader*>(Util::CompileShader(L"Data\\Shaders\\GPUParticles\\SimulateCS.hlsl", defines, "cs_5_0", "main", nullptr, nullptr)));
            if (!simulate_) throw std::runtime_error("Mesh Simulate shader unavailable; matched main pool must not use this candidate");
            Util::SetResourceName(simulate_.get(), "GPUParticles::MeshSimulateCS");
            // Commit the first candidate GPU command only after every fallible
            // allocation/compile/name operation. No throwing work follows this
            // submission, so a failed candidate never leaves queued state storage
            // outside the owner's resident/retirement ledger.
            const UINT zero[4]{};
            globals::d3d::context->ClearUnorderedAccessViewUint(states_->uav.get(), zero);
        }
    };
}
