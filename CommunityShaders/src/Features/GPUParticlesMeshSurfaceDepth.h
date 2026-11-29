#pragma once

#include "GPUParticlesMeshSurfaceBindings.h"
#include <d3dcompiler.h>
#include <wrl/client.h>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <exception>
#include <memory>
#include <string>
#include <utility>
#include <vector>

// The canonical project naming implementation; SDK fixtures provide this boundary.
namespace Util
{
	void SetResourceName(ID3D11DeviceChild* Resource, const char* Format, ...);
}

namespace GPUParticlesMesh::NativeSurface
{
	/**
	 * @brief Minimal depth adapter for the SAME native Lighting/eight-MRT surface pass.
	 * @details Prepare is an all-or-nothing preflight BEFORE any On depth submission.
	 *          On writes main depth in z-prepass. Off writes only its independent depth
	 *          and uint coverage, then shades against that SAME nearest depth. Once native
	 *          z-prepass is complete, the SAME frozen Off content may merge early for depth
	 *          consumers and merge again late before colour; merge neither clears nor
	 *          regenerates that content. Main depth writes clear covered stencil identity
	 *          to zero for ordinary non-focus Mesh, never untouched/discarded fragments.
	 *          The caller must freeze
	 *          identical coverage geometry/material and complete ALL required fallible CPU
	 *          uploads/dependencies before its first On write; later optional producer
	 *          refresh failure must not cancel the already-prepared colour submission.
	 *          The coverage producer must write coverage=1 and depth in the SAME surviving
	 *          fragment (no forced earlydepthstencil with discard). This owner does not
	 *          implement or certify that enclosing native callback/failure window.
	 *          This owner must outlive its draws; replace plans through Prepare so EVENT
	 *          retirement protects old GPU uses. Destruction requires the enclosing GPU
	 *          lifetime/retirement contract, as with other feature resource owners.
	 */
	class DepthResources
	{
		template<class T> using Ptr = Microsoft::WRL::ComPtr<T>;
		struct Identity
		{
			Ptr<ID3D11Device> device;
			Ptr<ID3D11DeviceContext> context;
			Ptr<ID3D11DepthStencilView> main;
			Ptr<ID3D11RenderTargetView> colour;
			Ptr<ID3D11Texture2D> mainTexture, colourTexture;
			D3D11_TEXTURE2D_DESC mainDescription{}, colourDescription{};
			D3D11_DEPTH_STENCIL_VIEW_DESC mainView{};
			D3D11_RENDER_TARGET_VIEW_DESC colourView{};
			D3D11_COMPARISON_FUNC comparison = D3D11_COMPARISON_NEVER;
			bool hasOff = false;

			// Only a successfully replaced plan may drop these active-identity borrows.
			// Queued uses follow the engine/driver's original resource lifetime; our
			// retirement record must not prolong old engine targets outside its budget.
			void ReleaseRetiredTargets() noexcept
			{
				main.Reset();
				colour.Reset();
				mainTexture.Reset();
				colourTexture.Reset();
			}
		};
		struct Plan
		{
			Identity identity;
			Ptr<ID3D11DepthStencilState> onWrite, colourEqual, colourWrite, mergeWrite;
			Ptr<ID3D11Texture2D> offDepth, offCoverage;
			Ptr<ID3D11DepthStencilView> offView;
			Ptr<ID3D11RenderTargetView> coverageTarget;
			Ptr<ID3D11ShaderResourceView> depthSource, coverageSource;
			Ptr<ID3D11VertexShader> mergeVertex;
			Ptr<ID3D11PixelShader> mergePixel;
			Ptr<ID3D11BlendState> noColour;
			Ptr<ID3D11RasterizerState> rasterizer;
			Ptr<ID3D11Query> completion;
			uint64_t bytes = 0;
		};
		std::unique_ptr<Plan> active;
		std::vector<std::unique_ptr<Plan>> retired;
		std::wstring shaderPath;
		bool ready = false, offCleared = false;

		static bool Fail(std::string& error, const char* message)
		{
			error = message;
			return false;
		}
		static bool Status(HRESULT status, std::string& error, const char* operation)
		{
			if (SUCCEEDED(status)) return true;
			char message[192]{};
			std::snprintf(message, sizeof(message), "%s (HRESULT=0x%08lX)", operation, static_cast<unsigned long>(status));
			return Fail(error, message);
		}
		static D3D11_COMPARISON_FUNC Inclusive(D3D11_COMPARISON_FUNC comparison) noexcept
		{
			return comparison == D3D11_COMPARISON_LESS || comparison == D3D11_COMPARISON_LESS_EQUAL ?
				D3D11_COMPARISON_LESS_EQUAL : D3D11_COMPARISON_GREATER_EQUAL;
		}
		static bool SupportedComparison(D3D11_COMPARISON_FUNC comparison) noexcept
		{
			return comparison == D3D11_COMPARISON_LESS || comparison == D3D11_COMPARISON_LESS_EQUAL ||
				comparison == D3D11_COMPARISON_GREATER || comparison == D3D11_COMPARISON_GREATER_EQUAL;
		}
		static bool HasStencil(DXGI_FORMAT view) noexcept
		{
			return view == DXGI_FORMAT_D24_UNORM_S8_UINT || view == DXGI_FORMAT_D32_FLOAT_S8X24_UINT;
		}
		static bool DepthFormat(DXGI_FORMAT texture, DXGI_FORMAT view) noexcept
		{
			return (view == DXGI_FORMAT_D16_UNORM && (texture == DXGI_FORMAT_R16_TYPELESS || texture == view)) ||
				(view == DXGI_FORMAT_D24_UNORM_S8_UINT && (texture == DXGI_FORMAT_R24G8_TYPELESS || texture == view)) ||
				(view == DXGI_FORMAT_D32_FLOAT && (texture == DXGI_FORMAT_R32_TYPELESS || texture == view)) ||
				(view == DXGI_FORMAT_D32_FLOAT_S8X24_UINT && (texture == DXGI_FORMAT_R32G8X24_TYPELESS || texture == view));
		}
		static bool SingleSurface(const D3D11_TEXTURE2D_DESC& description, UINT binding) noexcept
		{
			return description.Width && description.Height &&
				description.Width <= D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION && description.Height <= D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION &&
				description.MipLevels == 1 && description.ArraySize == 1 &&
				description.SampleDesc.Count == 1 && description.SampleDesc.Quality == 0 &&
				description.Usage == D3D11_USAGE_DEFAULT && description.CPUAccessFlags == 0 &&
				(description.BindFlags & binding) == binding;
		}
		template<class T> static bool Same(const T& left, const T& right) noexcept
		{
			return std::memcmp(&left, &right, sizeof(T)) == 0;
		}
		static bool Matches(const Identity& left, const Identity& right) noexcept
		{
			return left.device.Get() == right.device.Get() && left.context.Get() == right.context.Get() &&
				left.main.Get() == right.main.Get() && left.colour.Get() == right.colour.Get() &&
				left.mainTexture.Get() == right.mainTexture.Get() && left.colourTexture.Get() == right.colourTexture.Get() &&
				left.comparison == right.comparison && left.hasOff == right.hasOff &&
				Same(left.mainDescription, right.mainDescription) && Same(left.colourDescription, right.colourDescription) &&
				Same(left.mainView, right.mainView) && Same(left.colourView, right.colourView);
		}
		static bool Describe(ID3D11Device* device, ID3D11DeviceContext* context, ID3D11DepthStencilView* main,
			ID3D11RenderTargetView* colour, D3D11_COMPARISON_FUNC comparison, bool hasOff, Identity& identity, std::string& error)
		{
			if (!device || !context || !main || !colour) return Fail(error, "Surface depth requires device/context/main writable DSV/colour RTV");
			if (!SupportedComparison(comparison)) return Fail(error, "Surface depth supports LESS[_EQUAL]/GREATER[_EQUAL] only");
			if (context->GetType() != D3D11_DEVICE_CONTEXT_IMMEDIATE) return Fail(error, "Surface depth requires an immediate context");
			Ptr<ID3D11Device> contextDevice, depthDevice, colourDevice;
			context->GetDevice(&contextDevice);
			main->GetDevice(&depthDevice);
			colour->GetDevice(&colourDevice);
			if (device != contextDevice.Get() || device != depthDevice.Get() || device != colourDevice.Get())
				return Fail(error, "Surface depth device/context/view identity mismatch");
			if (!Status(device->GetDeviceRemovedReason(), error, "Surface depth device removed")) return false;
			main->GetDesc(&identity.mainView);
			colour->GetDesc(&identity.colourView);
			if (identity.mainView.ViewDimension != D3D11_DSV_DIMENSION_TEXTURE2D || identity.mainView.Texture2D.MipSlice != 0 || identity.mainView.Flags != 0 ||
				identity.colourView.ViewDimension != D3D11_RTV_DIMENSION_TEXTURE2D || identity.colourView.Texture2D.MipSlice != 0)
				return Fail(error, "Surface depth requires writable base-mip non-array non-MSAA Texture2D views");
			Ptr<ID3D11Resource> depthResource, colourResource;
			main->GetResource(&depthResource);
			colour->GetResource(&colourResource);
			if (!Status(depthResource.As(&identity.mainTexture), error, "Surface main Texture2D") ||
				!Status(colourResource.As(&identity.colourTexture), error, "Surface colour Texture2D")) return false;
			identity.mainTexture->GetDesc(&identity.mainDescription);
			identity.colourTexture->GetDesc(&identity.colourDescription);
			if (!SingleSurface(identity.mainDescription, D3D11_BIND_DEPTH_STENCIL) || !SingleSurface(identity.colourDescription, D3D11_BIND_RENDER_TARGET) ||
				identity.mainDescription.Width != identity.colourDescription.Width || identity.mainDescription.Height != identity.colourDescription.Height ||
				!DepthFormat(identity.mainDescription.Format, identity.mainView.Format))
				return Fail(error, "Surface main/colour size, format, usage, mip, array or sample contract unsupported");
			if (device->GetFeatureLevel() < D3D_FEATURE_LEVEL_11_0) return Fail(error, "Surface depth requires feature level 11_0");
			if (hasOff) {
				for (auto [format, required] : { std::pair{ DXGI_FORMAT_R32_TYPELESS, UINT(D3D11_FORMAT_SUPPORT_TEXTURE2D) },
					std::pair{ DXGI_FORMAT_D32_FLOAT, UINT(D3D11_FORMAT_SUPPORT_TEXTURE2D | D3D11_FORMAT_SUPPORT_DEPTH_STENCIL) },
					std::pair{ DXGI_FORMAT_R32_FLOAT, UINT(D3D11_FORMAT_SUPPORT_TEXTURE2D | D3D11_FORMAT_SUPPORT_SHADER_LOAD) },
					std::pair{ DXGI_FORMAT_R8_UINT, UINT(D3D11_FORMAT_SUPPORT_TEXTURE2D | D3D11_FORMAT_SUPPORT_RENDER_TARGET | D3D11_FORMAT_SUPPORT_SHADER_LOAD) } }) {
					UINT support = 0;
					if (!Status(device->CheckFormatSupport(format, &support), error, "Surface Off format support") || (support & required) != required)
						return Fail(error, "Surface Off R32 depth/R8_UINT coverage format support missing");
				}
			}
			identity.device = device; identity.context = context; identity.main = main; identity.colour = colour;
			identity.comparison = comparison; identity.hasOff = hasOff;
			return true;
		}
		static bool CreateDepthState(Plan& plan, D3D11_COMPARISON_FUNC comparison, D3D11_DEPTH_WRITE_MASK write,
			Ptr<ID3D11DepthStencilState>& state, const char* name, std::string& error)
		{
			D3D11_DEPTH_STENCIL_DESC description{};
			description.DepthEnable = TRUE; description.DepthWriteMask = write; description.DepthFunc = comparison;
			const bool clearMainStencil = write == D3D11_DEPTH_WRITE_MASK_ALL && HasStencil(plan.identity.mainView.Format);
			description.StencilEnable = clearMainStencil;
			description.StencilReadMask = clearMainStencil ? D3D11_DEFAULT_STENCIL_READ_MASK : 0;
			description.StencilWriteMask = clearMainStencil ? D3D11_DEFAULT_STENCIL_WRITE_MASK : 0;
			// ZERO is independent of the caller's StencilRef. Failed depth/stencil and
			// discarded material fragments keep the native background identity intact.
			// The shared inclusive write state is also used with Off's D32 DSV, where
			// no stencil plane exists and D3D11 ignores its stencil operations.
			description.FrontFace = { D3D11_STENCIL_OP_KEEP, D3D11_STENCIL_OP_KEEP,
				clearMainStencil ? D3D11_STENCIL_OP_ZERO : D3D11_STENCIL_OP_KEEP, D3D11_COMPARISON_ALWAYS };
			description.BackFace = description.FrontFace;
			if (!Status(plan.identity.device->CreateDepthStencilState(&description, &state), error, name)) return false;
			// D3D11 can return the SAME cached state for distinct roles/plans. Keep its
			// name descriptor-based so aliases never resize an existing debug-name blob.
			Util::SetResourceName(state.Get(), "GPUParticles::MeshSurfaceDepth State Compare %u Write %u Stencil %u", UINT(comparison), UINT(write), UINT(clearMainStencil));
			return true;
		}
		bool Build(Plan& plan, std::string& error) const
		{
			auto* device = plan.identity.device.Get();
			const auto comparison = plan.identity.comparison;
			if (!CreateDepthState(plan, comparison, D3D11_DEPTH_WRITE_MASK_ALL, plan.onWrite, "On Write", error) ||
				!CreateDepthState(plan, D3D11_COMPARISON_EQUAL, D3D11_DEPTH_WRITE_MASK_ZERO, plan.colourEqual, "Colour Equal", error)) return false;
			if (comparison == Inclusive(comparison)) plan.colourWrite = plan.onWrite;
			else if (!CreateDepthState(plan, Inclusive(comparison), D3D11_DEPTH_WRITE_MASK_ALL, plan.colourWrite, "Colour Off Inclusive Write", error)) return false;
			D3D11_QUERY_DESC query{ D3D11_QUERY_EVENT, 0 };
			if (!Status(device->CreateQuery(&query, &plan.completion), error, "Create surface retirement EVENT")) return false;
			Util::SetResourceName(plan.completion.Get(), "GPUParticles::MeshSurfaceDepth Retirement EVENT");
			if (!plan.identity.hasOff) return Status(device->GetDeviceRemovedReason(), error, "Surface On depth prepared device removed");

			D3D11_TEXTURE2D_DESC texture{};
			texture.Width = plan.identity.mainDescription.Width; texture.Height = plan.identity.mainDescription.Height;
			texture.MipLevels = texture.ArraySize = 1; texture.SampleDesc.Count = 1;
			texture.Format = DXGI_FORMAT_R32_TYPELESS; texture.Usage = D3D11_USAGE_DEFAULT;
			texture.BindFlags = D3D11_BIND_DEPTH_STENCIL | D3D11_BIND_SHADER_RESOURCE;
			if (!Status(device->CreateTexture2D(&texture, nullptr, &plan.offDepth), error, "Create surface Off R32 depth")) return false;
			Util::SetResourceName(plan.offDepth.Get(), "GPUParticles::MeshSurfaceDepth Off R32 Depth");
			D3D11_DEPTH_STENCIL_VIEW_DESC depthView{};
			depthView.Format = DXGI_FORMAT_D32_FLOAT; depthView.ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2D;
			if (!Status(device->CreateDepthStencilView(plan.offDepth.Get(), &depthView, &plan.offView), error, "Create surface Off DSV")) return false;
			Util::SetResourceName(plan.offView.Get(), "GPUParticles::MeshSurfaceDepth Off DSV");
			D3D11_SHADER_RESOURCE_VIEW_DESC source{};
			source.Format = DXGI_FORMAT_R32_FLOAT; source.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D; source.Texture2D.MipLevels = 1;
			if (!Status(device->CreateShaderResourceView(plan.offDepth.Get(), &source, &plan.depthSource), error, "Create surface Off depth SRV")) return false;
			Util::SetResourceName(plan.depthSource.Get(), "GPUParticles::MeshSurfaceDepth Off Depth SRV");
			texture.Format = DXGI_FORMAT_R8_UINT; texture.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
			if (!Status(device->CreateTexture2D(&texture, nullptr, &plan.offCoverage), error, "Create surface Off coverage R8_UINT")) return false;
			Util::SetResourceName(plan.offCoverage.Get(), "GPUParticles::MeshSurfaceDepth Off Coverage R8_UINT");
			if (!Status(device->CreateRenderTargetView(plan.offCoverage.Get(), nullptr, &plan.coverageTarget), error, "Create surface coverage RTV")) return false;
			Util::SetResourceName(plan.coverageTarget.Get(), "GPUParticles::MeshSurfaceDepth Off Coverage RTV");
			source.Format = DXGI_FORMAT_R8_UINT;
			if (!Status(device->CreateShaderResourceView(plan.offCoverage.Get(), &source, &plan.coverageSource), error, "Create surface coverage SRV")) return false;
			Util::SetResourceName(plan.coverageSource.Get(), "GPUParticles::MeshSurfaceDepth Off Coverage SRV");

			// Compiled only for a new Off plan, never on matching per-frame Prepare.
			Ptr<ID3DBlob> vertexCode, pixelCode, diagnostics;
			const D3D_SHADER_MACRO vertexDefines[]{ { "VSHADER", "1" }, { nullptr, nullptr } };
			const D3D_SHADER_MACRO pixelDefines[]{ { "PSHADER", "1" }, { nullptr, nullptr } };
			const UINT flags = D3DCOMPILE_ENABLE_STRICTNESS | D3DCOMPILE_WARNINGS_ARE_ERRORS | D3DCOMPILE_OPTIMIZATION_LEVEL3;
			if (!Status(D3DCompileFromFile(shaderPath.c_str(), vertexDefines, nullptr, "main", "vs_5_0", flags, 0, &vertexCode, &diagnostics), error, "Compile surface merge VS")) return false;
			diagnostics.Reset();
			if (!Status(D3DCompileFromFile(shaderPath.c_str(), pixelDefines, nullptr, "main", "ps_5_0", flags, 0, &pixelCode, &diagnostics), error, "Compile surface merge PS")) return false;
			if (!Status(device->CreateVertexShader(vertexCode->GetBufferPointer(), vertexCode->GetBufferSize(), nullptr, &plan.mergeVertex), error, "Create surface merge VS") ||
				!Status(device->CreatePixelShader(pixelCode->GetBufferPointer(), pixelCode->GetBufferSize(), nullptr, &plan.mergePixel), error, "Create surface merge PS")) return false;
			Util::SetResourceName(plan.mergeVertex.Get(), "GPUParticles::MeshSurfaceDepth Merge VS");
			Util::SetResourceName(plan.mergePixel.Get(), "GPUParticles::MeshSurfaceDepth Merge PS");
			if (!CreateDepthState(plan, D3D11_COMPARISON_ALWAYS, D3D11_DEPTH_WRITE_MASK_ALL, plan.mergeWrite, "Merge Always Write", error)) return false;
			D3D11_BLEND_DESC blend{};
			for (auto& target : blend.RenderTarget) {
				target.SrcBlend = target.SrcBlendAlpha = D3D11_BLEND_ONE;
				target.DestBlend = target.DestBlendAlpha = D3D11_BLEND_ZERO;
				target.BlendOp = target.BlendOpAlpha = D3D11_BLEND_OP_ADD;
			}
			if (!Status(device->CreateBlendState(&blend, &plan.noColour), error, "Create surface no-colour blend")) return false;
			Util::SetResourceName(plan.noColour.Get(), "GPUParticles::MeshSurfaceDepth Merge No Colour Blend");
			D3D11_RASTERIZER_DESC rasterizer{};
			rasterizer.FillMode = D3D11_FILL_SOLID; rasterizer.CullMode = D3D11_CULL_NONE; rasterizer.DepthClipEnable = TRUE;
			if (!Status(device->CreateRasterizerState(&rasterizer, &plan.rasterizer), error, "Create surface merge rasterizer")) return false;
			// D3D11 interns identical state descriptors; the decal bridge shares this
			// object too, so both owners use the same canonical debug identity.
			Util::SetResourceName(plan.rasterizer.Get(), "Deferred::SurfaceComposition Fullscreen Rasterizer");
			return Status(device->GetDeviceRemovedReason(), error, "Surface depth prepared device removed");
		}
		bool Usable(std::string& error)
		{
			if (!ready || !active) return Fail(error, "Surface depth has no ready plan for the latest Prepare");
			if (Status(active->identity.device->GetDeviceRemovedReason(), error, "Surface depth device removed")) return true;
			ready = offCleared = false;
			return false;
		}

	public:
		// Logical owned-allocation allowance, NOT a claim about driver physical residency.
		// Textures use nominal format payload (R32=4, R8_UINT=1 bytes/pixel); each unique
		// per-plan texture/view/shader/state/query costs another 4096. No owned buffers,
		// no staging/readback, no constant upload. Borrowed main/colour/device/context
		// references do not create or charge their external allocations. Retired plans
		// release main/colour views and textures; only the active identity borrows them.
		// Driver sharing between owned plans is not subtracted: old+new overlap is conservative.
		static constexpr uint64_t ObjectCharge = 4096;
		/** @brief Complete new-plan charge; zero for unsupported dimensions/comparison. */
		static uint64_t RequiredBytes(UINT width, UINT height, D3D11_COMPARISON_FUNC comparison, bool hasOff) noexcept
		{
			if (!width || !height || width > D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION || height > D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION || !SupportedComparison(comparison)) return 0;
			const uint64_t baseObjects = comparison == Inclusive(comparison) ? 3 : 4; // states + retirement query
			return baseObjects * ObjectCharge + (hasOff ? uint64_t(width) * height * 5 + 11 * ObjectCharge : 0);
		}
		/** @brief Packaged standalone shader path; optional override is for SDK/resource-provider hosts. */
		explicit DepthResources(std::wstring mergeShaderPath = L"Data\\Shaders\\GPUParticles\\MeshSurfaceDepthMerge.hlsl") : shaderPath(std::move(mergeShaderPath)) {}
		DepthResources(const DepthResources&) = delete;
		DepthResources& operator=(const DepthResources&) = delete;

		/** @brief All active + not-yet-reclaimed retired nominal GPU allocations, including shaders. */
		uint64_t OwnedBytes() const noexcept
		{
			return (active ? active->bytes : 0) + RetiredBytes();
		}
		/** @brief Pending retired allowance; only an actual EVENT completion permits reclamation. */
		uint64_t RetiredBytes() const noexcept
		{
			uint64_t bytes = 0;
			for (const auto& plan : retired) bytes += plan->bytes;
			return bytes;
		}
		/** @brief Whether the most recent Prepare succeeded (failed identities never expose the old plan). */
		bool Ready() const noexcept { return ready && active && SUCCEEDED(active->identity.device->GetDeviceRemovedReason()); }

		/**
		 * @brief Validate identity/full descriptors and transactionally prepare every required object.
		 * @details Matching plans allocate/compile nothing. Failure retains old ownership but unpublishes
		 *          ALL accessors. Budget covers active + candidate + retired simultaneously. No clear,
		 *          draw, copy, Map or Flush occurs here; only an old-plan retirement EVENT is submitted
		 *          after ALL candidate creation and vector reservation have succeeded.
		 */
		bool Prepare(ID3D11Device* device, ID3D11DeviceContext* context, ID3D11DepthStencilView* main,
			ID3D11RenderTargetView* colour, D3D11_COMPARISON_FUNC comparison, bool hasOff,
			uint64_t maximumOwnedBytes, std::string& error)
		{
			ready = offCleared = false;
			error.clear();
			try {
				Identity identity;
				if (!Describe(device, context, main, colour, comparison, hasOff, identity, error)) return false;
				const uint64_t resident = OwnedBytes();
				if (resident > maximumOwnedBytes) return Fail(error, "Surface depth owned budget below active + retired");
				if (active && Matches(active->identity, identity)) { ready = true; return true; }
				const uint64_t candidateBytes = RequiredBytes(identity.mainDescription.Width, identity.mainDescription.Height, comparison, hasOff);
				if (candidateBytes > maximumOwnedBytes - resident)
					return Fail(error, "Surface depth owned peak budget exceeded (active + candidate + retired)");
				if (active) retired.reserve(retired.size() + 1);
				auto candidate = std::make_unique<Plan>();
				candidate->identity = std::move(identity); candidate->bytes = candidateBytes;
				if (!Build(*candidate, error)) return false;
				// No fallible operation or allocation after marking old GPU last use.
				if (active) {
					active->identity.context->End(active->completion.Get());
					active->identity.ReleaseRetiredTargets();
					retired.push_back(std::move(active));
				}
				active = std::move(candidate);
				ready = true;
				return true;
			} catch (const std::exception& exception) {
				error = std::string("Surface depth preparation failed: ") + exception.what();
				return false;
			}
		}

		/** @brief Main z-prepass exact-comparison write; passing non-focus fragments zero any stencil plane. */
		ID3D11DepthStencilState* OnWriteState() const noexcept { return Ready() ? active->onWrite.Get() : nullptr; }
		/** @brief Depth EQUAL/no writes for frozen prepassed geometry. */
		ID3D11DepthStencilState* ColorEqualState() const noexcept { return Ready() ? active->colourEqual.Get() : nullptr; }
		/** @brief Inclusive comparison/write ALL; also valid for Off depth and frozen Off colour draws. */
		ID3D11DepthStencilState* ColorWriteState() const noexcept { return Ready() ? active->colourWrite.Get() : nullptr; }
		/** @brief Inclusive Off nearest-surface write includes legitimate far-depth=clear fragments. */
		ID3D11DepthStencilState* OffWriteState() const noexcept { return Ready() && active->identity.hasOff ? active->colourWrite.Get() : nullptr; }
		/** @brief Independent writable Off DSV; never aliases scene/main depth. */
		ID3D11DepthStencilView* OffDepthView() const noexcept { return Ready() ? active->offView.Get() : nullptr; }
		/** @brief R8_UINT target for material-surviving fragments writing uint(1). */
		ID3D11RenderTargetView* OffCoverageTarget() const noexcept { return Ready() ? active->coverageTarget.Get() : nullptr; }
		/** @brief Non-filtered Off depth source (also useful for independent SDK verification). */
		ID3D11ShaderResourceView* OffDepthSource() const noexcept { return Ready() ? active->depthSource.Get() : nullptr; }
		/** @brief Explicit uint coverage source; depth-clear equality is NOT a coverage test. */
		ID3D11ShaderResourceView* OffCoverageSource() const noexcept { return Ready() ? active->coverageSource.Get() : nullptr; }

		/** @brief Clear Off depth to comparison far and coverage to zero, preserving all binding state. */
		bool ClearOff(std::string& error)
		{
			error.clear(); offCleared = false;
			if (!Usable(error)) return false;
			if (!active->identity.hasOff) return Fail(error, "Surface depth ClearOff requires a ready Off plan");
			auto* context = active->identity.context.Get();
			{
				Bindings bindings(context);
				context->ClearDepthStencilView(active->offView.Get(), D3D11_CLEAR_DEPTH,
					Inclusive(active->identity.comparison) == D3D11_COMPARISON_LESS_EQUAL ? 1.0f : 0.0f, 0);
				const float uncovered[4]{};
				context->ClearRenderTargetView(active->coverageTarget.Get(), uncovered);
			}
			offCleared = Status(active->identity.device->GetDeviceRemovedReason(), error, "Surface Off clear device removed");
			return offCleared;
		}

		/**
		 * @brief Repeatable early/late coverage-masked main depth write; scene depth is never sampled/minned.
		 * @details Passing covered fragments also zero an existing stencil plane (ordinary non-focus identity).
		 *          ClearOff/Prepare delimit content validity; repeated merges require unchanged frozen depth,
		 *          coverage and material/geometry, without another clear, upload or regeneration.
		 *          Use the SAME actual texture-pixel viewport as frozen Off geometry, including nonzero
		 *          origin/DR/partially out-of-texture guardband. Scissoring is disabled only inside the
		 *          existing Bindings guard; coverage still bounds valid fragments. Does not touch index,
		 *          extra IA slots, scissors, SO, predication, or other-stage CB/samplers. All changed state,
		 *          aliases in all six SRV stages, UAVs and actual shader class instances are restored.
		 */
		bool MergeOffToMain(const D3D11_VIEWPORT& viewport, std::string& error)
		{
			error.clear();
			if (!Usable(error)) return false;
			if (!active->identity.hasOff || !offCleared)
				return Fail(error, "Surface depth merge requires a ready and cleared Off plan");
			if (!std::isfinite(viewport.TopLeftX) || !std::isfinite(viewport.TopLeftY) || !std::isfinite(viewport.Width) || !std::isfinite(viewport.Height) ||
				!std::isfinite(viewport.MinDepth) || !std::isfinite(viewport.MaxDepth) || viewport.Width <= 0 || viewport.Height <= 0 ||
				viewport.TopLeftX < D3D11_VIEWPORT_BOUNDS_MIN || viewport.TopLeftY < D3D11_VIEWPORT_BOUNDS_MIN ||
				viewport.TopLeftX + viewport.Width > D3D11_VIEWPORT_BOUNDS_MAX || viewport.TopLeftY + viewport.Height > D3D11_VIEWPORT_BOUNDS_MAX ||
				viewport.MinDepth < 0 || viewport.MaxDepth > 1 || viewport.MinDepth > viewport.MaxDepth)
				return Fail(error, "Surface depth merge viewport outside D3D11 bounds");
			auto* context = active->identity.context.Get();
			{
				Bindings bindings(context);
				context->IASetInputLayout(nullptr);
				context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
				context->VSSetShader(active->mergeVertex.Get(), nullptr, 0);
				context->PSSetShader(active->mergePixel.Get(), nullptr, 0);
				context->RSSetState(active->rasterizer.Get());
				context->RSSetViewports(1, &viewport);
				context->OMSetRenderTargets(0, nullptr, active->identity.main.Get());
				context->OMSetBlendState(active->noColour.Get(), nullptr, UINT(-1));
				context->OMSetDepthStencilState(active->mergeWrite.Get(), 0);
				ID3D11ShaderResourceView* sources[]{ active->depthSource.Get(), active->coverageSource.Get() };
				context->PSSetShaderResources(0, 2, sources);
				context->Draw(3, 0);
			}
			return Status(active->identity.device->GetDeviceRemovedReason(), error, "Surface depth merge device removed");
		}

		/** @brief Poll each original immediate context's EVENT with DONOTFLUSH; never waits or maps. */
		void Poll() noexcept
		{
			std::erase_if(retired, [](const std::unique_ptr<Plan>& plan) {
				if (FAILED(plan->identity.device->GetDeviceRemovedReason())) return true;
				BOOL complete = FALSE;
				return plan->identity.context->GetData(plan->completion.Get(), &complete, sizeof(complete), D3D11_ASYNC_GETDATA_DONOTFLUSH) == S_OK && complete;
			});
		}
	};
}
