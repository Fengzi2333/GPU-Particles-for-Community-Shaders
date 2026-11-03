#pragma once
#include <cstdint>
#include <d3d11.h>
#include <wrl/client.h>
#include "ParticleLightingResources.h"

namespace ParticleShadowAtlas
{
	// Production passes a noexcept wrapper around Util::SetResourceName.
	using NamingCallback = void (*)(ID3D11DeviceChild*, const char*) noexcept;

	/** Owns one bounded, whole-array shadow snapshot. Render-thread use only. */
	class Snapshot
	{
	public:
		Snapshot() noexcept = default;
		Snapshot(const Snapshot&) = delete;
		Snapshot& operator=(const Snapshot&) = delete;

		/**
		 * Copy an unbound source into an independently owned DEFAULT texture.
		 * Caller must unbind source/destination from all write targets (including OM)
		 * and related SRVs before calling, and serialize immediate-context access.
		 * No pipeline state is changed here. Neither source nor destination may be
		 * mapped. Retained View() references must be released/unbound before rebuild
		 * or Reset(), otherwise their lifetime can defeat the single-allocation cap.
		 * Naming is required for success; nullptr fails closed without allocating.
		 * CopyResource is asynchronous and void: publication means the validated copy
		 * was enqueued on a healthy device, not that GPU execution has completed.
		 */
		bool Capture(ID3D11Device* device, ID3D11DeviceContext* context,
			ID3D11Texture2D* source, const D3D11_SHADER_RESOURCE_VIEW_DESC& sourceView,
			uint32_t frame, uint64_t epoch, NamingCallback name = nullptr) noexcept
		{
			Invalidate();
			reason_ = "invalid_arguments"; result_ = S_OK;
			if (!device || !context || !source || !epoch || !name) return false;
			reason_ = "context_not_immediate";
			if (context->GetType() != D3D11_DEVICE_CONTEXT_IMMEDIATE) return false;
			reason_ = "device_removed_before_capture";
			if (FAILED(result_ = device->GetDeviceRemovedReason())) return false;
			reason_ = "source_aliases_snapshot";
			if (source == texture_.Get()) return false;

			Microsoft::WRL::ComPtr<ID3D11Device> owner;
			context->GetDevice(owner.GetAddressOf());
			if (owner.Get() != device) return Fail("context_device_mismatch");
			owner.Reset();
			source->GetDevice(owner.GetAddressOf());
			if (owner.Get() != device) return Fail("source_device_mismatch");

			D3D11_TEXTURE2D_DESC sourceDescription{};
			source->GetDesc(&sourceDescription);
			auto plan = ParticleLighting::DescribeDepthSnapshot(sourceDescription, sourceView);
			if (!plan.accepted) return Fail(plan.reason);
			plan.key.device = device;
			const bool rebuild = !texture_ || !(key_ == plan.key);
			if (rebuild) {
				// Release the old allocation BEFORE creating the replacement, never two
				// atlas allocations owned concurrently, including on creation failure.
				Reset();
				D3D11_TEXTURE2D_DESC description{};
				description.Width = sourceDescription.Width;
				description.Height = sourceDescription.Height;
				description.ArraySize = sourceDescription.ArraySize;
				description.MipLevels = 1;
				description.Format = plan.texture.Format;
				description.SampleDesc.Count = 1;
				description.Usage = D3D11_USAGE_DEFAULT;
				description.BindFlags = D3D11_BIND_SHADER_RESOURCE;
				if (FAILED(result_ = device->CreateTexture2D(&description, nullptr, texture_.GetAddressOf()))) {
					Reset();
					return Fail("create_texture");
				}
				name(texture_.Get(), "GPUParticles::ShadowAtlasSnapshot");
				if (FAILED(result_ = device->CreateShaderResourceView(texture_.Get(), &sourceView, view_.GetAddressOf()))) {
					Reset();
					return Fail("create_view");
				}
				name(view_.Get(), "GPUParticles::ShadowAtlasSnapshotSRV");
				key_ = plan.key;
				bytes_ = plan.bytes;
			}
			if (FAILED(result_ = device->GetDeviceRemovedReason())) return Fail("device_removed_before_copy");
			context->CopyResource(texture_.Get(), source);
			if (FAILED(result_ = device->GetDeviceRemovedReason())) return Fail("device_removed_after_copy");
			frame_ = frame;
			epoch_ = epoch;
			valid_ = true;
			reason_ = "captured";
			return true;
		}

		/** Invalidate publication without reallocating the reusable GPU storage. */
		void Invalidate() noexcept { valid_ = false; frame_ = 0; epoch_ = 0; }
		/** Release owned resources and all publication metadata. */
		void Reset() noexcept
		{
			Invalidate();
			view_.Reset();
			texture_.Reset();
			bytes_ = 0;
			key_ = {};
		}
		/** True only for the exact successfully captured nonzero epoch and frame. */
		bool Ready(uint32_t frame, uint64_t epoch) const noexcept
		{
			return valid_ && epoch != 0 && frame_ == frame && epoch_ == epoch;
		}
		/** Borrowed SRV; nullptr whenever publication is invalid. */
		ID3D11ShaderResourceView* View() const noexcept { return valid_ ? view_.Get() : nullptr; }
		/** Logical source-format storage bytes retained, including slices outside the SRV. */
		uint64_t Bytes() const noexcept { return bytes_; }

		/** Last Capture outcome, retained across invalidation/reset for diagnosis. */
		const char* LastReason() const noexcept { return reason_; }
		/** HRESULT from the existing failing/succeeding device call; no extra query. */
		HRESULT LastResult() const noexcept { return result_; }

	private:
		bool Fail(const char* reason) noexcept { reason_ = reason; return false; }
		const char* reason_{ "not_called" };
		HRESULT result_{ S_OK };
		Microsoft::WRL::ComPtr<ID3D11Texture2D> texture_;
		Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> view_;
		uint64_t bytes_ = 0;
		uint64_t epoch_ = 0;
		uint32_t frame_ = 0;
		ParticleLighting::DepthSnapshotKey key_{};
		bool valid_ = false;
	};
}
