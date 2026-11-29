#pragma once

#include "../Features/GPUParticlesRibbonBindings.h"
#include <array>
#include <cstdint>
#include <d3d11_1.h>
#include <wrl/client.h>

namespace Util
{
	/** @brief Failure category for preflighting or queuing final main-surface depth publication. */
	enum class SceneDepthPublicationError
	{
		None,
		NotPrepared,
		MissingResource,
		UnsupportedDescriptor,
		ResourceDeviceMismatch,
		ResourceViewMismatch,
		ResourceAlias,
		ShaderUnavailable,
		ResourcesChanged,
		OutputMergerStillBound,
		DeviceRemoved
	};

	/** @brief CPU validation/queueing result; success never means GPU completion. */
	struct SceneDepthPublicationResult
	{
		SceneDepthPublicationError error = SceneDepthPublicationError::None;
		HRESULT result = S_OK;
		bool commandsQueued = false;
		explicit operator bool() const noexcept { return error == SceneDepthPublicationError::None && SUCCEEDED(result); }
	};

	/**
	 * @brief Borrowed CS-owned resources; views must name the exact supplied textures, never substituted scene views.
	 * @details Supports one mip/layer, non-MSAA, DEFAULT D24S8/R32 typeless main depth and same-family copy.
	 * Terrain Blending additionally requires its existing R32_FLOAT/R16_UNORM textures, SRVs, UAVs and direct-publication shader.
	 */
	struct SceneDepthPublicationResources
	{
		ID3D11Device* device = nullptr;
		ID3D11DeviceContext* context = nullptr;
		ID3D11Texture2D* mainDepthTexture = nullptr;
		ID3D11ShaderResourceView* originalMainDepthShaderResourceView = nullptr;
		ID3D11Texture2D* postPrepassDepthTexture = nullptr;
		ID3D11ShaderResourceView* originalPostPrepassDepthShaderResourceView = nullptr;
		bool terrainBlendingActive = false;
		ID3D11Texture2D* blendedDepthTexture = nullptr;
		ID3D11ShaderResourceView* blendedDepthShaderResourceView = nullptr;
		ID3D11UnorderedAccessView* blendedDepthUnorderedAccessView = nullptr;
		ID3D11Texture2D* blendedDepthTexture16 = nullptr;
		ID3D11ShaderResourceView* blendedDepthShaderResourceView16 = nullptr;
		ID3D11UnorderedAccessView* blendedDepthUnorderedAccessView16 = nullptr;
		ID3D11ComputeShader* finalSceneDepthPublicationShader = nullptr;

		bool operator==(const SceneDepthPublicationResources&) const = default;
	};

	/**
	 * @brief Allocation-free D3D adapter for existing CS scene-depth resources, independent of game wrappers.
	 * @details Prepare before geometry submission; Publish once after it, before scene consumers. The caller owns
	 * OM/viewport restoration and MUST unbind every OM RTV, DSV (including read-only DSVs), and UAV before Publish.
	 * Publication saves/restores touched CS state and all-stage SRV aliases. It neither changes the scene-depth
	 * selection policy nor resolves MSAA, allocates textures/buffers, reads back, flushes or waits for the GPU.
	 */
	class SceneDepthPublication
	{
		template <class T> using ComPtr = Microsoft::WRL::ComPtr<T>;
		SceneDepthPublicationResources preparedResources{};
		ComPtr<ID3D11Device> retainedDevice;
		std::array<ComPtr<ID3D11DeviceChild>, 12> retainedChildren{};
		bool prepared = false;

		static SceneDepthPublicationResult Failure(SceneDepthPublicationError error, HRESULT result = E_INVALIDARG) noexcept
		{
			return { error, result, false };
		}

		static bool SameDevice(ID3D11DeviceChild* child, ID3D11Device* device) noexcept
		{
			if (!child) return false;
			ComPtr<ID3D11Device> owner;
			child->GetDevice(owner.GetAddressOf());
			return owner.Get() == device;
		}

		static bool ViewNamesTexture(ID3D11View* view, ID3D11Texture2D* texture) noexcept
		{
			if (!view || !texture) return false;
			ComPtr<ID3D11Resource> resource;
			ComPtr<ID3D11Texture2D> viewedTexture;
			view->GetResource(resource.GetAddressOf());
			return resource && SUCCEEDED(resource.As(&viewedTexture)) && viewedTexture.Get() == texture;
		}

		static UINT DepthFamily(DXGI_FORMAT format) noexcept
		{
			switch (format) {
			case DXGI_FORMAT_R24G8_TYPELESS:
			case DXGI_FORMAT_D24_UNORM_S8_UINT:
			case DXGI_FORMAT_R24_UNORM_X8_TYPELESS: return 24;
			case DXGI_FORMAT_R32_TYPELESS:
			case DXGI_FORMAT_D32_FLOAT:
			case DXGI_FORMAT_R32_FLOAT: return 32;
			default: return 0;
			}
		}

		static bool SupportedTexture(const D3D11_TEXTURE2D_DESC& desc) noexcept
		{
			return desc.Width != 0 && desc.Height != 0 && desc.Width <= D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION &&
			       desc.Height <= D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION && desc.MipLevels == 1 && desc.ArraySize == 1 &&
			       desc.SampleDesc.Count == 1 && desc.SampleDesc.Quality == 0 && desc.Usage == D3D11_USAGE_DEFAULT &&
			       desc.CPUAccessFlags == 0 && desc.MiscFlags == 0;
		}

		static bool ShaderResourceDescriptor(ID3D11ShaderResourceView* view, DXGI_FORMAT format) noexcept
		{
			D3D11_SHADER_RESOURCE_VIEW_DESC desc{};
			view->GetDesc(&desc);
			return desc.Format == format && desc.ViewDimension == D3D11_SRV_DIMENSION_TEXTURE2D &&
			       desc.Texture2D.MostDetailedMip == 0 && desc.Texture2D.MipLevels == 1;
		}

		static bool UnorderedAccessDescriptor(ID3D11UnorderedAccessView* view, DXGI_FORMAT format) noexcept
		{
			D3D11_UNORDERED_ACCESS_VIEW_DESC desc{};
			view->GetDesc(&desc);
			return desc.Format == format && desc.ViewDimension == D3D11_UAV_DIMENSION_TEXTURE2D && desc.Texture2D.MipSlice == 0;
		}

		static UINT UnorderedAccessSlotCount(ID3D11Device* device) noexcept
		{
			return device->GetFeatureLevel() >= D3D_FEATURE_LEVEL_11_1 ? D3D11_1_UAV_SLOT_COUNT : D3D11_PS_CS_UAV_REGISTER_COUNT;
		}

		static bool OutputMergerUnbound(const SceneDepthPublicationResources& resources) noexcept
		{
			std::array<ID3D11RenderTargetView*, D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT> targets{};
			std::array<ID3D11UnorderedAccessView*, D3D11_1_UAV_SLOT_COUNT> outputs{};
			ID3D11DepthStencilView* depth = nullptr;
			resources.context->OMGetRenderTargets(static_cast<UINT>(targets.size()), targets.data(), &depth);
			resources.context->OMGetRenderTargetsAndUnorderedAccessViews(0, nullptr, nullptr, 0, UnorderedAccessSlotCount(resources.device), outputs.data());
			bool unbound = depth == nullptr;
			if (depth) depth->Release();
			for (auto* target : targets) { unbound &= target == nullptr; if (target) target->Release(); }
			for (auto* output : outputs) { unbound &= output == nullptr; if (output) output->Release(); }
			return unbound;
		}

		// ProducerBindings owns legacy u0-u7. Only FL11.1's additional CS slots need a narrow complement.
		struct AdditionalComputeUnorderedAccessBindings
		{
			ID3D11DeviceContext* context;
			std::array<ID3D11UnorderedAccessView*, D3D11_1_UAV_SLOT_COUNT - D3D11_PS_CS_UAV_REGISTER_COUNT> views{};
			UINT count;
			explicit AdditionalComputeUnorderedAccessBindings(const SceneDepthPublicationResources& resources) noexcept :
				context(resources.context), count(UnorderedAccessSlotCount(resources.device) - D3D11_PS_CS_UAV_REGISTER_COUNT)
			{
				if (!count) return;
				context->CSGetUnorderedAccessViews(D3D11_PS_CS_UAV_REGISTER_COUNT, count, views.data());
				std::array<ID3D11UnorderedAccessView*, D3D11_1_UAV_SLOT_COUNT - D3D11_PS_CS_UAV_REGISTER_COUNT> empty{};
				context->CSSetUnorderedAccessViews(D3D11_PS_CS_UAV_REGISTER_COUNT, count, empty.data(), nullptr);
			}
			~AdditionalComputeUnorderedAccessBindings()
			{
				if (!count) return;
				std::array<UINT, D3D11_1_UAV_SLOT_COUNT - D3D11_PS_CS_UAV_REGISTER_COUNT> preserve;
				preserve.fill(UINT(-1));
				context->CSSetUnorderedAccessViews(D3D11_PS_CS_UAV_REGISTER_COUNT, count, views.data(), preserve.data());
				for (auto* view : views) if (view) view->Release();
			}
		};

	public:
		/** @brief Actual additional texture/buffer allocation: zero; caller accounts for its cached shader object separately. */
		static constexpr std::uint64_t AdditionalTextureBufferBytes = 0;

		SceneDepthPublication() = default;
		SceneDepthPublication(const SceneDepthPublication&) = delete;
		SceneDepthPublication& operator=(const SceneDepthPublication&) = delete;

		/** @brief Clear the single-use preparation and all retained COM references; performs no GPU work or compilation. */
		void Invalidate() noexcept
		{
			prepared = false;
			preparedResources = {};
			for (auto& child : retainedChildren) child.Reset();
			retainedDevice.Reset();
		}

		/** @brief Whether a successful Prepare remains unconsumed; not a GPU completion indication. */
		bool IsPrepared() const noexcept { return prepared; }

		/** @brief Validate borrowed identities/descriptors without creating objects; shader may be omitted only for compilation preflight. */
		static SceneDepthPublicationResult ValidateResources(const SceneDepthPublicationResources& resources, bool requireShader = true) noexcept
		{
			using Error = SceneDepthPublicationError;
			if (!resources.device || !resources.context || !resources.mainDepthTexture || !resources.originalMainDepthShaderResourceView ||
				!resources.postPrepassDepthTexture || !resources.originalPostPrepassDepthShaderResourceView)
				return Failure(Error::MissingResource, E_POINTER);
			if (resources.device->GetFeatureLevel() < D3D_FEATURE_LEVEL_11_0 || resources.context->GetType() != D3D11_DEVICE_CONTEXT_IMMEDIATE)
				return Failure(Error::UnsupportedDescriptor);
			const HRESULT removed = resources.device->GetDeviceRemovedReason();
			if (FAILED(removed)) return Failure(Error::DeviceRemoved, removed);
			const std::array<ID3D11DeviceChild*, 5> baseChildren{ resources.context, resources.mainDepthTexture,
				resources.originalMainDepthShaderResourceView, resources.postPrepassDepthTexture, resources.originalPostPrepassDepthShaderResourceView };
			for (auto* child : baseChildren) if (!SameDevice(child, resources.device)) return Failure(Error::ResourceDeviceMismatch);
			if (!ViewNamesTexture(resources.originalMainDepthShaderResourceView, resources.mainDepthTexture) ||
				!ViewNamesTexture(resources.originalPostPrepassDepthShaderResourceView, resources.postPrepassDepthTexture))
				return Failure(Error::ResourceViewMismatch);
			if (resources.mainDepthTexture == resources.postPrepassDepthTexture) return Failure(Error::ResourceAlias);

			D3D11_TEXTURE2D_DESC main{}, post{};
			resources.mainDepthTexture->GetDesc(&main);
			resources.postPrepassDepthTexture->GetDesc(&post);
			const UINT family = DepthFamily(main.Format);
			const DXGI_FORMAT depthViewFormat = family == 24 ? DXGI_FORMAT_R24_UNORM_X8_TYPELESS : DXGI_FORMAT_R32_FLOAT;
			if (!SupportedTexture(main) || !SupportedTexture(post) ||
				(main.Format != DXGI_FORMAT_R24G8_TYPELESS && main.Format != DXGI_FORMAT_R32_TYPELESS) ||
				family == 0 || DepthFamily(post.Format) != family || main.Width != post.Width || main.Height != post.Height ||
				(main.BindFlags & (D3D11_BIND_DEPTH_STENCIL | D3D11_BIND_SHADER_RESOURCE)) != (D3D11_BIND_DEPTH_STENCIL | D3D11_BIND_SHADER_RESOURCE) ||
				!(post.BindFlags & D3D11_BIND_SHADER_RESOURCE) ||
				!ShaderResourceDescriptor(resources.originalMainDepthShaderResourceView, depthViewFormat) ||
				!ShaderResourceDescriptor(resources.originalPostPrepassDepthShaderResourceView, depthViewFormat))
				return Failure(Error::UnsupportedDescriptor);

			if (!resources.terrainBlendingActive) return {};
			if (!resources.blendedDepthTexture || !resources.blendedDepthShaderResourceView || !resources.blendedDepthUnorderedAccessView ||
				!resources.blendedDepthTexture16 || !resources.blendedDepthShaderResourceView16 || !resources.blendedDepthUnorderedAccessView16)
				return Failure(Error::MissingResource, E_POINTER);
			if (requireShader && !resources.finalSceneDepthPublicationShader) return Failure(Error::ShaderUnavailable, E_POINTER);
			const std::array<ID3D11DeviceChild*, 7> blendChildren{ resources.blendedDepthTexture, resources.blendedDepthShaderResourceView,
				resources.blendedDepthUnorderedAccessView, resources.blendedDepthTexture16, resources.blendedDepthShaderResourceView16,
				resources.blendedDepthUnorderedAccessView16, resources.finalSceneDepthPublicationShader };
			for (auto* child : blendChildren) if (child && !SameDevice(child, resources.device)) return Failure(Error::ResourceDeviceMismatch);
			const std::array<ID3D11Texture2D*, 4> textures{ resources.mainDepthTexture, resources.postPrepassDepthTexture, resources.blendedDepthTexture, resources.blendedDepthTexture16 };
			for (size_t i = 0; i < textures.size(); ++i)
				for (size_t j = i + 1; j < textures.size(); ++j) if (textures[i] == textures[j]) return Failure(Error::ResourceAlias);
			const std::array<ID3D11ShaderResourceView*, 2> inputs{ resources.blendedDepthShaderResourceView, resources.blendedDepthShaderResourceView16 };
			const std::array<ID3D11UnorderedAccessView*, 2> outputs{ resources.blendedDepthUnorderedAccessView, resources.blendedDepthUnorderedAccessView16 };
			const std::array<DXGI_FORMAT, 2> formats{ DXGI_FORMAT_R32_FLOAT, DXGI_FORMAT_R16_UNORM };
			for (size_t i = 0; i < formats.size(); ++i) {
				if (!ViewNamesTexture(inputs[i], textures[i + 2]) || !ViewNamesTexture(outputs[i], textures[i + 2])) return Failure(Error::ResourceViewMismatch);
				D3D11_TEXTURE2D_DESC blend{};
				textures[i + 2]->GetDesc(&blend);
				UINT support = 0;
				if (!SupportedTexture(blend) || blend.Width != main.Width || blend.Height != main.Height || blend.Format != formats[i] ||
					(blend.BindFlags & (D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS)) != (D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS) ||
					!ShaderResourceDescriptor(inputs[i], formats[i]) || !UnorderedAccessDescriptor(outputs[i], formats[i]) ||
					FAILED(resources.device->CheckFormatSupport(formats[i], &support)) || !(support & D3D11_FORMAT_SUPPORT_TYPED_UNORDERED_ACCESS_VIEW))
					return Failure(Error::UnsupportedDescriptor);
			}
			return {};
		}

		/** @brief Preflight before geometry; a failed or repeated Prepare always discards the old preparation. */
		SceneDepthPublicationResult Prepare(const SceneDepthPublicationResources& resources) noexcept
		{
			Invalidate();
			auto result = ValidateResources(resources);
			if (!result) return result;
			preparedResources = resources;
			retainedDevice = resources.device;
			const std::array<ID3D11DeviceChild*, 12> children{ resources.context, resources.mainDepthTexture,
				resources.originalMainDepthShaderResourceView, resources.postPrepassDepthTexture, resources.originalPostPrepassDepthShaderResourceView,
				resources.blendedDepthTexture, resources.blendedDepthShaderResourceView, resources.blendedDepthUnorderedAccessView,
				resources.blendedDepthTexture16, resources.blendedDepthShaderResourceView16, resources.blendedDepthUnorderedAccessView16,
				resources.finalSceneDepthPublicationShader };
			for (size_t i = 0; i < children.size(); ++i) retainedChildren[i] = children[i];
			prepared = true;
			return result;
		}

		/**
		 * @brief Consume preparation and queue same-family CopyResource plus optional final-depth TB dispatch.
		 * @details All OM outputs must already be unbound by the caller. Revalidates exact current identities/device;
		 * failure issues no copy/dispatch and leaves no preparation. Success queues work only, without GPU synchronization.
		 */
		SceneDepthPublicationResult Publish(const SceneDepthPublicationResources& resources) noexcept
		{
			using Error = SceneDepthPublicationError;
			if (!prepared) return Failure(Error::NotPrepared, E_UNEXPECTED);
			prepared = false;
			auto result = resources == preparedResources ? ValidateResources(resources) : Failure(Error::ResourcesChanged, E_UNEXPECTED);
			if (result && !OutputMergerUnbound(resources)) result = Failure(Error::OutputMergerStillBound, DXGI_ERROR_INVALID_CALL);
			if (result) {
				AdditionalComputeUnorderedAccessBindings additionalBindings(resources);
				GPUParticlesRibbon::ProducerBindings bindings(resources.context, std::array<ID3D11Resource*, 4>{
					resources.mainDepthTexture, resources.postPrepassDepthTexture, resources.blendedDepthTexture, resources.blendedDepthTexture16 });
				resources.context->CopyResource(resources.postPrepassDepthTexture, resources.mainDepthTexture);
				if (resources.terrainBlendingActive) {
					resources.context->CSSetShaderResources(0, 1, &resources.originalMainDepthShaderResourceView);
					const std::array<ID3D11UnorderedAccessView*, 2> outputs{ resources.blendedDepthUnorderedAccessView, resources.blendedDepthUnorderedAccessView16 };
					resources.context->CSSetUnorderedAccessViews(0, static_cast<UINT>(outputs.size()), outputs.data(), nullptr);
					resources.context->CSSetShader(resources.finalSceneDepthPublicationShader, nullptr, 0);
					// The direct variant uses dimensions from t0 and no b5/b6/b12 (or other inherited constants).
					D3D11_TEXTURE2D_DESC desc{};
					resources.mainDepthTexture->GetDesc(&desc);
					resources.context->Dispatch((desc.Width + 7) / 8, (desc.Height + 7) / 8, 1);
				}
				result.commandsQueued = true;
			}
			Invalidate();
			return result;
		}
	};
}
