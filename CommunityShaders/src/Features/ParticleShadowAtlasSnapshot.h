#pragma once
#include <cstdint>
#include <d3d11.h>
#include <wrl/client.h>
#include <vector>
#include <algorithm>
#include <type_traits>
#include "ParticleLightingResources.h"

namespace ParticleShadowAtlas
{
    using NamingCallback = void (*)(ID3D11DeviceChild*, const char*) noexcept;
    /** @brief Mesh-only capture must authorize current/retired Mesh bytes plus the prospective allocation before Create. */
    struct CaptureBudget
    {
        bool meshOnly = false;
        void* owner = nullptr;
        bool (*authorize)(void*, uint64_t residentMeshBytes, uint64_t candidateMeshBytes) noexcept = nullptr;
        // Optional failure checkpoint, before any command using a candidate; nullptr in production.
        bool (*beforeOperation)(const char*) noexcept = nullptr;
    };

    /** @brief Whole-array snapshots with transactional creation and same-device EVENT retirement. */
    class Snapshot
    {
        struct Allocation
        {
            Microsoft::WRL::ComPtr<ID3D11Texture2D> texture;
            Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> view;
            Microsoft::WRL::ComPtr<ID3D11Device> device;
            Microsoft::WRL::ComPtr<ID3D11DeviceContext> context;
            Microsoft::WRL::ComPtr<ID3D11Query> completion;
            ParticleLighting::DepthSnapshotKey key;
            uint64_t bytes = 0;
            bool mesh = false, submitted = false;
            NamingCallback name = nullptr;
        };
        static_assert(std::is_nothrow_move_constructible_v<Allocation> && std::is_nothrow_move_assignable_v<Allocation>);
        Allocation current_;
        std::vector<Allocation> retired_;
        const char* reason_ = "not_called";
        HRESULT result_ = S_OK;
        uint64_t epoch_ = 0;
        uint32_t frame_ = 0;
        bool valid_ = false;

        bool Fail(const char* reason) noexcept { reason_ = reason; return false; }
        bool PrepareRetirement(Microsoft::WRL::ComPtr<ID3D11Query>& query) noexcept
        {
            if (!current_.texture || !current_.submitted || FAILED(current_.device->GetDeviceRemovedReason())) return true;
            try { retired_.reserve(retired_.size() + 1); }
            catch (...) { return Fail("retirement_storage"); }
            const D3D11_QUERY_DESC description{D3D11_QUERY_EVENT, 0};
            if (FAILED(result_ = current_.device->CreateQuery(&description, query.GetAddressOf()))) return Fail("retirement_query");
            current_.name(query.Get(), "GPUParticles::ShadowAtlasRetirement");
            return true;
        }
        void CommitRetirement(Microsoft::WRL::ComPtr<ID3D11Query> query) noexcept
        {
            if (query) {
                current_.context->End(query.Get());
                current_.completion = std::move(query);
                // Capacity and nothrow element moves were established before any command.
                retired_.push_back(std::move(current_));
            }
            current_ = {};
        }
    public:
        Snapshot() noexcept = default;
        Snapshot(const Snapshot&) = delete;
        Snapshot& operator=(const Snapshot&) = delete;

        /**
         * @brief Validate, authorize, create ALL candidate objects, then commit and enqueue CopyResource.
         * Publication proves healthy CPU submission, not GPU completion. Caller serializes the immediate
         * context and releases borrowed views/unbinds related write/read aliases before rebuild/reset.
         * Failed candidates have never been submitted; old submitted allocations remain owned/charged.
         * No allocation, callback or other throwing operation follows retirement/copy submission.
         */
        bool Capture(ID3D11Device* device, ID3D11DeviceContext* context,
            ID3D11Texture2D* source, const D3D11_SHADER_RESOURCE_VIEW_DESC& sourceView,
            uint32_t frame, uint64_t epoch, NamingCallback name = nullptr, CaptureBudget budget = {}) noexcept
        {
            Invalidate(); Poll();
            struct CleanupBaseline {
                Snapshot& snapshot; bool meshOnly;
                ~CleanupBaseline() { if(meshOnly && !snapshot.valid_ && snapshot.current_.texture && !snapshot.current_.mesh)snapshot.Reset(); }
            } cleanup{*this,budget.meshOnly};
            reason_ = "invalid_arguments"; result_ = S_OK;
            if (!device || !context || !source || !epoch || !name) return false;
            if (context->GetType() != D3D11_DEVICE_CONTEXT_IMMEDIATE) return Fail("context_not_immediate");
            if (FAILED(result_ = device->GetDeviceRemovedReason())) return Fail("device_removed_before_capture");
            if (source == current_.texture.Get()) return Fail("source_aliases_snapshot");
            Microsoft::WRL::ComPtr<ID3D11Device> owner;
            context->GetDevice(owner.GetAddressOf());
            if (owner.Get() != device) return Fail("context_device_mismatch");
            owner.Reset(); source->GetDevice(owner.GetAddressOf());
            if (owner.Get() != device) return Fail("source_device_mismatch");
            D3D11_TEXTURE2D_DESC sourceDescription{}; source->GetDesc(&sourceDescription);
            auto plan = ParticleLighting::DescribeDepthSnapshot(sourceDescription, sourceView);
            if (!plan.accepted) return Fail(plan.reason);
            plan.key.device = device;
            const bool rebuild = !current_.texture || !(current_.key == plan.key);
            const uint64_t candidateCharge = budget.meshOnly && (rebuild || !current_.mesh) ? plan.bytes : 0;
            if (budget.meshOnly && (!budget.authorize || !budget.authorize(budget.owner, MeshBytes(), candidateCharge)))
                return Fail("mesh_peak_budget");
            const auto checkpoint = [&](const char* operation) noexcept { return !budget.beforeOperation || budget.beforeOperation(operation); };
            Allocation candidate;
            Microsoft::WRL::ComPtr<ID3D11Query> retirement;
            if (rebuild) {
                if (!checkpoint("retirement") || !PrepareRetirement(retirement)) return Fail("retirement_preparation");
                D3D11_TEXTURE2D_DESC description{};
                description.Width = sourceDescription.Width; description.Height = sourceDescription.Height;
                description.ArraySize = sourceDescription.ArraySize; description.MipLevels = 1;
                description.Format = plan.texture.Format; description.SampleDesc.Count = 1;
                description.Usage = D3D11_USAGE_DEFAULT; description.BindFlags = D3D11_BIND_SHADER_RESOURCE;
                if (!checkpoint("texture")) return Fail("texture_checkpoint");
                if (FAILED(result_ = device->CreateTexture2D(&description, nullptr, candidate.texture.GetAddressOf()))) return Fail("create_texture");
                name(candidate.texture.Get(), "GPUParticles::ShadowAtlasSnapshot");
                if (!checkpoint("view")) return Fail("view_checkpoint");
                if (FAILED(result_ = device->CreateShaderResourceView(candidate.texture.Get(), &sourceView, candidate.view.GetAddressOf()))) return Fail("create_view");
                name(candidate.view.Get(), "GPUParticles::ShadowAtlasSnapshotSRV");
                candidate.device = device; candidate.context = context; candidate.key = plan.key;
                candidate.bytes = plan.bytes; candidate.mesh = budget.meshOnly; candidate.name = name;
            }
            if (!checkpoint("copy")) return Fail("copy_checkpoint");
            if (FAILED(result_ = device->GetDeviceRemovedReason())) return Fail("device_removed_before_copy");
            // Everything fallible is finished. These moves retain old/new GPU resources before submission.
            if (rebuild) { CommitRetirement(std::move(retirement)); current_ = std::move(candidate); }
            // Mesh-only reuse also takes over residency: without Mesh, the legacy producer would Reset it.
            current_.mesh = budget.meshOnly;
            current_.submitted = true;
            context->CopyResource(current_.texture.Get(), source);
            if (FAILED(result_ = device->GetDeviceRemovedReason())) return Fail("device_removed_after_copy");
            frame_ = frame; epoch_ = epoch; valid_ = true; reason_ = "captured";
            return true;
        }
        void Invalidate() noexcept { valid_ = false; frame_ = 0; epoch_ = 0; }
        /** @brief Reset publication; submitted resources retire by EVENT rather than being silently uncharged. */
        void Reset() noexcept
        {
            Invalidate(); Poll();
            Microsoft::WRL::ComPtr<ID3D11Query> retirement;
            if (PrepareRetirement(retirement)) CommitRetirement(std::move(retirement));
        }
        /** @brief Nonblocking render-thread poll; removal or S_OK/TRUE is the only release proof. */
        void Poll() noexcept
        {
            std::erase_if(retired_, [](Allocation& allocation) {
                if (FAILED(allocation.device->GetDeviceRemovedReason())) return true;
                BOOL completed = FALSE;
                return allocation.context->GetData(allocation.completion.Get(), &completed, sizeof(completed), D3D11_ASYNC_GETDATA_DONOTFLUSH) == S_OK && completed;
            });
        }
        bool Ready(uint32_t frame, uint64_t epoch) const noexcept { return valid_ && epoch && frame_ == frame && epoch_ == epoch; }
        ID3D11ShaderResourceView* View() const noexcept { return valid_ ? current_.view.Get() : nullptr; }
        /** @brief Current allocation only, even if unpublished after a failed capture. */
        uint64_t Bytes() const noexcept { return current_.bytes; }
        uint64_t ResidentBytes() const noexcept { uint64_t bytes = current_.bytes; for (const auto& allocation : retired_) bytes += allocation.bytes; return bytes; }
        uint64_t MeshBytes() const noexcept { uint64_t bytes = current_.mesh ? current_.bytes : 0; for (const auto& allocation : retired_) if (allocation.mesh) bytes += allocation.bytes; return bytes; }
        const char* LastReason() const noexcept { return reason_; }
        HRESULT LastResult() const noexcept { return result_; }
    };
}
