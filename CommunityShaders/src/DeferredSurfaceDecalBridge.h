#pragma once

#include <d3d11.h>
#include <d3d11_1.h>
#include <d3dcompiler.h>
#include <wrl/client.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <utility>
#include <vector>

// This adapter deliberately reuses the existing NativeSurface binding window.
// This is a declared dependency on the Mesh adapter, not another state-backup system.
#include "Features/GPUParticlesMeshSurfaceBindings.h"

namespace Util
{
	void SetResourceName(ID3D11DeviceChild* resource, const char* format, ...);
}

namespace DeferredSurfaceDecalBridge
{
	struct Inputs
	{
		ID3D11Device* device = nullptr;
		ID3D11DeviceContext* context = nullptr;
		ID3D11RenderTargetView* noSunTarget = nullptr;
		ID3D11ShaderResourceView* noSunSource = nullptr;
		ID3D11RenderTargetView* maskTarget = nullptr;
		ID3D11ShaderResourceView* maskSource = nullptr;
		ID3D11Texture2D* nativeAOTexture = nullptr;
		ID3D11RenderTargetView* nativeAOTarget = nullptr;
		ID3D11ShaderResourceView* nativeAOSource = nullptr;
		ID3D11RenderTargetView* mainTarget = nullptr;
		D3D11_VIEWPORT viewport{};
		uint64_t surfaceGeneration = 0, targetGeneration = 0, viewportGeneration = 0;
	};

	/** @brief Caller association of the actual bound native PS with its original DXBC, never a variant. */
	struct DrawProof
	{
		ID3D11PixelShader* pixelShader = nullptr;
		const void* pixelBytecode = nullptr;
		size_t pixelBytecodeSize = 0;
		bool nonPixelSideEffectsAbsent = false;
	};
	enum class DrawResult { Skipped, Mirrored, Rejected };

	/**
	 * @brief Output-only native decal bridge; NEVER changes renderer target tables or cancels a native draw.
	 * @details Prepare all fixed shaders/state/snapshot before first On depth. Call InitialiseNativeAO
	 * before Mesh colour, BeginDecals after colour, mirror BEFORE each unconditional original draw,
	 * EndDecals before SSS/composite. The caller swaps MASKS2 to matched original R16 for native draws,
	 * then restores RGBA32. Native PS/VS, input, coverage and blending are reused, at ONE EXTRA native
	 * draw/PS execution per eligible main draw. Performance is not measured here. Rejection neutralises
	 * only source diffuse solar T at EndDecals; native colour/depth and decal AO are never cancelled.
	 * Owner must outlive GPU use; use Release/Poll before destruction, as for other resource owners.
	 */
	class Resources
	{
		template<class T> using Ptr = Microsoft::WRL::ComPtr<T>;
		struct Surface
		{
			Ptr<ID3D11Texture2D> texture;
			Ptr<ID3D11RenderTargetView> target;
			Ptr<ID3D11ShaderResourceView> source;
			D3D11_TEXTURE2D_DESC description{};
			D3D11_RENDER_TARGET_VIEW_DESC targetDescription{};
			D3D11_SHADER_RESOURCE_VIEW_DESC sourceDescription{};
			void Release() noexcept { texture.Reset(); target.Reset(); source.Reset(); }
		};
		struct Plan
		{
			Ptr<ID3D11Device> device;
			Ptr<ID3D11DeviceContext> context;
			Surface noSun, mask, nativeAO, main;
			D3D11_VIEWPORT viewport{};
			uint64_t surfaceGeneration = 0, targetGeneration = 0, viewportGeneration = 0, bytes = 0;
			Ptr<ID3D11Texture2D> snapshot;
			Ptr<ID3D11ShaderResourceView> snapshotSource;
			Ptr<ID3D11VertexShader> vertex;
			Ptr<ID3D11PixelShader> initialiseAO, clearAO, restoreSource, neutraliseSource;
			Ptr<ID3D11BlendState> writeAll, writeRG;
			Ptr<ID3D11DepthStencilState> noDepth;
			Ptr<ID3D11RasterizerState> rasterizer;
			Ptr<ID3D11Query> completion;
			bool retiring = false;
			void ReleaseTargets() noexcept { noSun.Release(); mask.Release(); nativeAO.Release(); main.Release(); }
		};
		std::unique_ptr<Plan> active;
		std::vector<std::unique_ptr<Plan>> retired;
		std::wstring shaderPath;
		bool ready = false, initialised = false, begun = false, qualified = false;
		std::string qualificationReason;

		using GetViews = void (STDMETHODCALLTYPE ID3D11DeviceContext::*)(UINT, UINT, ID3D11ShaderResourceView**);
		static constexpr std::array<GetViews, 6> resourceGetters{
			&ID3D11DeviceContext::VSGetShaderResources, &ID3D11DeviceContext::HSGetShaderResources,
			&ID3D11DeviceContext::DSGetShaderResources, &ID3D11DeviceContext::GSGetShaderResources,
			&ID3D11DeviceContext::PSGetShaderResources, &ID3D11DeviceContext::CSGetShaderResources
		};
		static bool Fail(std::string& error, const char* text) { error = text; return false; }
		static bool Status(HRESULT result, std::string& error, const char* operation)
		{
			if (SUCCEEDED(result)) return true;
			char text[192]{};
			std::snprintf(text, sizeof(text), "%s (HRESULT=0x%08lX)", operation, static_cast<unsigned long>(result));
			return Fail(error, text);
		}
		template<class T> static bool Same(const T& a, const T& b) noexcept { return std::memcmp(&a, &b, sizeof(T)) == 0; }
		static bool SameSurface(const Surface& a, const Surface& b) noexcept
		{
			return a.texture == b.texture && a.target == b.target && a.source == b.source &&
				Same(a.description, b.description) && Same(a.targetDescription, b.targetDescription) && Same(a.sourceDescription, b.sourceDescription);
		}
		static bool Matches(const Plan& a, const Plan& b) noexcept
		{
			return !a.retiring && a.device == b.device && a.context == b.context &&
				SameSurface(a.noSun, b.noSun) && SameSurface(a.mask, b.mask) && SameSurface(a.nativeAO, b.nativeAO) && SameSurface(a.main, b.main) &&
				Same(a.viewport, b.viewport) && a.surfaceGeneration == b.surfaceGeneration &&
				a.targetGeneration == b.targetGeneration && a.viewportGeneration == b.viewportGeneration;
		}
		static bool DescribeSurface(ID3D11Device* device, ID3D11RenderTargetView* target,
			ID3D11ShaderResourceView* source, DXGI_FORMAT format, Surface& surface, std::string& error)
		{
			if (!target) return Fail(error, "Decal bridge requires non-null target views");
			Ptr<ID3D11Device> owner; target->GetDevice(&owner);
			if (owner.Get() != device) return Fail(error, "Decal bridge target device mismatch");
			Ptr<ID3D11Resource> resource; target->GetResource(&resource);
			if (!Status(resource.As(&surface.texture), error, "Decal bridge Texture2D")) return false;
			target->GetDesc(&surface.targetDescription);
			surface.texture->GetDesc(&surface.description);
			const auto& d = surface.description; const auto& v = surface.targetDescription;
			if (!d.Width || !d.Height || d.Width > D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION || d.Height > D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION ||
				d.Format != format || d.MipLevels != 1 || d.ArraySize != 1 || d.SampleDesc.Count != 1 || d.SampleDesc.Quality ||
				d.Usage != D3D11_USAGE_DEFAULT || d.CPUAccessFlags || d.MiscFlags || !(d.BindFlags & D3D11_BIND_RENDER_TARGET) ||
				v.Format != format || v.ViewDimension != D3D11_RTV_DIMENSION_TEXTURE2D || v.Texture2D.MipSlice)
				return Fail(error, "Decal bridge unsupported target format/size/sample/usage/view");
			if (source) {
				owner.Reset(); source->GetDevice(&owner);
				Ptr<ID3D11Resource> sampleResource; source->GetResource(&sampleResource);
				source->GetDesc(&surface.sourceDescription);
				const auto& s = surface.sourceDescription;
				if (owner.Get() != device || sampleResource.Get() != surface.texture.Get() || s.Format != format ||
					s.ViewDimension != D3D11_SRV_DIMENSION_TEXTURE2D || s.Texture2D.MostDetailedMip ||
					(s.Texture2D.MipLevels != 1 && s.Texture2D.MipLevels != UINT(-1)))
					return Fail(error, "Decal bridge SRV identity/format/view mismatch");
			}
			surface.target = target; surface.source = source;
			return true;
		}
		static bool Describe(const Inputs& input, Plan& plan, std::string& error)
		{
			if (!input.device || !input.context || !input.noSunSource || !input.maskSource || !input.nativeAOSource || !input.nativeAOTexture ||
				!input.surfaceGeneration || !input.targetGeneration || !input.viewportGeneration)
				return Fail(error, "Decal bridge missing device/context/source/native AO/generation");
			Ptr<ID3D11Device> owner; input.context->GetDevice(&owner);
			if (owner.Get() != input.device || input.context->GetType() != D3D11_DEVICE_CONTEXT_IMMEDIATE || input.device->GetFeatureLevel() < D3D_FEATURE_LEVEL_11_0)
				return Fail(error, "Decal bridge requires same-device immediate FL11 context");
			if (!Status(input.device->GetDeviceRemovedReason(), error, "Decal bridge device removed")) return false;
			D3D11_RENDER_TARGET_VIEW_DESC mainView{};
			if (!input.mainTarget) return Fail(error, "Decal bridge missing actual main RTV");
			input.mainTarget->GetDesc(&mainView);
			if (mainView.Format != DXGI_FORMAT_R11G11B10_FLOAT && mainView.Format != DXGI_FORMAT_R16G16B16A16_FLOAT)
				return Fail(error, "Decal bridge supports R11G11B10_FLOAT/RGBA16_FLOAT main only");
			if (!DescribeSurface(input.device, input.noSunTarget, input.noSunSource, DXGI_FORMAT_R32G32B32A32_FLOAT, plan.noSun, error) ||
				!DescribeSurface(input.device, input.maskTarget, input.maskSource, DXGI_FORMAT_R11G11B10_FLOAT, plan.mask, error) ||
				!DescribeSurface(input.device, input.nativeAOTarget, input.nativeAOSource, DXGI_FORMAT_R16_UNORM, plan.nativeAO, error) ||
				!DescribeSurface(input.device, input.mainTarget, nullptr, mainView.Format, plan.main, error)) return false;
			const auto width = plan.noSun.description.Width, height = plan.noSun.description.Height;
			if (input.nativeAOTexture != plan.nativeAO.texture.Get()) return Fail(error, "Decal bridge native AO texture/views mismatch");
			const Surface* surfaces[]{ &plan.noSun, &plan.mask, &plan.nativeAO, &plan.main };
			for (size_t index = 0; index < std::size(surfaces); ++index) {
				if (surfaces[index]->description.Width != width || surfaces[index]->description.Height != height)
					return Fail(error, "Decal bridge full-target dimensions mismatch");
				for (size_t other = 0; other < index; ++other)
					if (surfaces[index]->texture == surfaces[other]->texture) return Fail(error, "Decal bridge targets must be distinct resources");
			}
			const auto& v = input.viewport;
			if (!std::isfinite(v.TopLeftX) || !std::isfinite(v.TopLeftY) || !std::isfinite(v.Width) || !std::isfinite(v.Height) ||
				!std::isfinite(v.MinDepth) || !std::isfinite(v.MaxDepth) || v.Width <= 0 || v.Height <= 0 ||
				v.TopLeftX < D3D11_VIEWPORT_BOUNDS_MIN || v.TopLeftY < D3D11_VIEWPORT_BOUNDS_MIN ||
				v.TopLeftX + v.Width > D3D11_VIEWPORT_BOUNDS_MAX || v.TopLeftY + v.Height > D3D11_VIEWPORT_BOUNDS_MAX ||
				v.MinDepth < 0 || v.MaxDepth > 1 || v.MinDepth > v.MaxDepth)
				return Fail(error, "Decal bridge invalid actual surface viewport");
			plan.device = input.device; plan.context = input.context; plan.viewport = v;
			plan.surfaceGeneration = input.surfaceGeneration; plan.targetGeneration = input.targetGeneration; plan.viewportGeneration = input.viewportGeneration;
			return true;
		}
		bool Build(Plan& plan, std::string& error)
		{
			auto* device = plan.device.Get();
			auto description = plan.mask.description;
			description.BindFlags = D3D11_BIND_SHADER_RESOURCE;
			if (!Status(device->CreateTexture2D(&description, nullptr, &plan.snapshot), error, "Create decal frozen R11 mask") ||
				!Status(device->CreateShaderResourceView(plan.snapshot.Get(), nullptr, &plan.snapshotSource), error, "Create decal frozen mask SRV")) return false;
			Util::SetResourceName(plan.snapshot.Get(), "Deferred::SurfaceDecal Frozen R11 Mask");
			Util::SetResourceName(plan.snapshotSource.Get(), "Deferred::SurfaceDecal Frozen Mask SRV");
			const D3D_SHADER_MACRO defines[]{ { "VSHADER", "1" }, { nullptr, nullptr } };
			const UINT flags = D3DCOMPILE_ENABLE_STRICTNESS | D3DCOMPILE_WARNINGS_ARE_ERRORS | D3DCOMPILE_OPTIMIZATION_LEVEL3;
			Ptr<ID3DBlob> code, diagnostics;
			if (!Status(D3DCompileFromFile(shaderPath.c_str(), defines, nullptr, "FullscreenVS", "vs_5_0", flags, 0, &code, &diagnostics), error, "Compile decal bridge fixed VS") ||
				!Status(device->CreateVertexShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &plan.vertex), error, "Create decal bridge fixed VS")) return false;
			Util::SetResourceName(plan.vertex.Get(), "Deferred::SurfaceDecal Fullscreen VS");
			struct PixelStage { const char* entry; Ptr<ID3D11PixelShader>* shader; };
			const PixelStage pixelStages[]{ { "InitialiseAO", &plan.initialiseAO }, { "ClearSourceAO", &plan.clearAO },
				{ "RestoreSource", &plan.restoreSource }, { "NeutraliseSource", &plan.neutraliseSource } };
			for (const auto& stage : pixelStages) {
				code.Reset(); diagnostics.Reset();
				if (!Status(D3DCompileFromFile(shaderPath.c_str(), nullptr, nullptr, stage.entry, "ps_5_0", flags, 0, &code, &diagnostics), error, stage.entry) ||
					!Status(device->CreatePixelShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, stage.shader->GetAddressOf()), error, stage.entry)) return false;
				Util::SetResourceName(stage.shader->Get(), "Deferred::SurfaceDecal %s PS", stage.entry);
			}
			D3D11_BLEND_DESC blend{};
			blend.RenderTarget[0] = { FALSE, D3D11_BLEND_ONE, D3D11_BLEND_ZERO, D3D11_BLEND_OP_ADD,
				D3D11_BLEND_ONE, D3D11_BLEND_ZERO, D3D11_BLEND_OP_ADD, D3D11_COLOR_WRITE_ENABLE_ALL };
			if (!Status(device->CreateBlendState(&blend, &plan.writeAll), error, "Create decal bridge overwrite blend")) return false;
			Util::SetResourceName(plan.writeAll.Get(), "Deferred::SurfaceDecal Write All");
			blend.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_RED | D3D11_COLOR_WRITE_ENABLE_GREEN;
			if (!Status(device->CreateBlendState(&blend, &plan.writeRG), error, "Create decal bridge RG-only blend")) return false;
			Util::SetResourceName(plan.writeRG.Get(), "Deferred::SurfaceDecal Write RG");
			D3D11_DEPTH_STENCIL_DESC depth{};
			depth.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO; depth.DepthFunc = D3D11_COMPARISON_ALWAYS;
			if (!Status(device->CreateDepthStencilState(&depth, &plan.noDepth), error, "Create decal bridge no-depth state")) return false;
			Util::SetResourceName(plan.noDepth.Get(), "Deferred::SurfaceDecal No Depth");
			D3D11_RASTERIZER_DESC rasterizer{};
			rasterizer.FillMode = D3D11_FILL_SOLID; rasterizer.CullMode = D3D11_CULL_NONE; rasterizer.DepthClipEnable = TRUE;
			if (!Status(device->CreateRasterizerState(&rasterizer, &plan.rasterizer), error, "Create decal bridge fullscreen rasterizer")) return false;
			// Same descriptor/object as the native Mesh depth merge; do not rename
			// the D3D11-interned state to a different-sized private-data string.
			Util::SetResourceName(plan.rasterizer.Get(), "Deferred::SurfaceComposition Fullscreen Rasterizer");
			const D3D11_QUERY_DESC query{ D3D11_QUERY_EVENT, 0 };
			if (!Status(device->CreateQuery(&query, &plan.completion), error, "Create decal bridge retirement EVENT")) return false;
			Util::SetResourceName(plan.completion.Get(), "Deferred::SurfaceDecal Retirement EVENT");
			return Status(device->GetDeviceRemovedReason(), error, "Decal bridge prepared device removed");
		}
		void Invalidate() noexcept
		{
			ready = initialised = begun = qualified = false;
			if (!active || active->retiring) return;
			active->context->End(active->completion.Get());
			active->retiring = true;
			// Never turn a normal borrowed engine target into an uncharged retirement backing.
			active->ReleaseTargets();
		}
		static bool Complete(const Plan& plan) noexcept
		{
			if (FAILED(plan.device->GetDeviceRemovedReason())) return true;
			BOOL done = FALSE;
			return plan.retiring && plan.context->GetData(plan.completion.Get(), &done, sizeof(done), D3D11_ASYNC_GETDATA_DONOTFLUSH) == S_OK && done;
		}
		bool Usable(std::string& error)
		{
			if (!Ready()) return Fail(error, "Decal bridge has no ready plan");
			return true;
		}
		void FixedPass(ID3D11PixelShader* pixel, ID3D11RenderTargetView* target, ID3D11ShaderResourceView* source, bool rgOnly)
		{
			auto* context = active->context.Get();
			// The shared guard does not own predication: this tiny extension changes only that state.
			struct PredicateWindow {
				ID3D11DeviceContext* context;
				Ptr<ID3D11Predicate> predicate; BOOL value = FALSE;
				explicit PredicateWindow(ID3D11DeviceContext* c) : context(c) { c->GetPredication(&predicate, &value); c->SetPredication(nullptr, FALSE); }
				~PredicateWindow() { context->SetPredication(predicate.Get(), value); }
			} predicate(context);
			GPUParticlesMesh::NativeSurface::Bindings bindings(context);
			const D3D11_VIEWPORT wholeTexture{ 0, 0, float(active->noSun.description.Width), float(active->noSun.description.Height), 0, 1 };
			context->IASetInputLayout(nullptr); context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
			context->VSSetShader(active->vertex.Get(), nullptr, 0); context->PSSetShader(pixel, nullptr, 0);
			context->RSSetState(active->rasterizer.Get()); context->RSSetViewports(1, &wholeTexture);
			context->OMSetRenderTargets(1, &target, nullptr);
			context->OMSetDepthStencilState(active->noDepth.Get(), 0);
			context->OMSetBlendState(rgOnly ? active->writeRG.Get() : active->writeAll.Get(), nullptr, UINT(-1));
			context->PSSetShaderResources(0, 1, &source);
			context->Draw(3, 0);
		}
		static bool RGBFactor(D3D11_BLEND factor) noexcept
		{
			switch (factor) {
			case D3D11_BLEND_ZERO: case D3D11_BLEND_ONE: case D3D11_BLEND_SRC_COLOR: case D3D11_BLEND_INV_SRC_COLOR:
			case D3D11_BLEND_DEST_COLOR: case D3D11_BLEND_INV_DEST_COLOR: case D3D11_BLEND_SRC_ALPHA: case D3D11_BLEND_INV_SRC_ALPHA:
			case D3D11_BLEND_BLEND_FACTOR: case D3D11_BLEND_INV_BLEND_FACTOR: return true;
			default: return false;
			}
		}
		static bool KeepStencil(const D3D11_DEPTH_STENCILOP_DESC& face) noexcept
		{
			return face.StencilFailOp == D3D11_STENCIL_OP_KEEP && face.StencilDepthFailOp == D3D11_STENCIL_OP_KEEP && face.StencilPassOp == D3D11_STENCIL_OP_KEEP;
		}
		static bool Aliases(ID3D11View* view, ID3D11Resource* texture) noexcept
		{
			if (!view) return false;
			Ptr<ID3D11Resource> resource; view->GetResource(&resource);
			return resource.Get() == texture;
		}
		bool Eligible(ID3D11DeviceContext* context, const DrawProof& proof, std::string& error)
		{
			Ptr<ID3D11DepthStencilState> depth; UINT reference = 0;
			context->OMGetDepthStencilState(&depth, &reference);
			// Null is D3D11's default depth-write ALL, NOT read-only.
			if (!depth) return Fail(error, "Decal bridge depth writes enabled (default state)");
			D3D11_DEPTH_STENCIL_DESC d{}; depth->GetDesc(&d);
			if (d.DepthWriteMask != D3D11_DEPTH_WRITE_MASK_ZERO) return Fail(error, "Decal bridge depth writes enabled");
			if (d.StencilEnable && d.StencilWriteMask && (!KeepStencil(d.FrontFace) || !KeepStencil(d.BackFace)))
				return Fail(error, "Decal bridge stencil writes enabled");
			ID3D11Buffer* streams[D3D11_SO_BUFFER_SLOT_COUNT]{};
			context->SOGetTargets(D3D11_SO_BUFFER_SLOT_COUNT, streams);
			bool streamOutput = false;
			for (auto* stream : streams) if (stream) { streamOutput = true; stream->Release(); }
			if (streamOutput || !proof.nonPixelSideEffectsAbsent) return Fail(error, "Decal bridge stream-output/nonpixel side effects not excluded");
			const UINT uavCount = active->device->GetFeatureLevel() >= D3D_FEATURE_LEVEL_11_1 ? D3D11_1_UAV_SLOT_COUNT : D3D11_PS_CS_UAV_REGISTER_COUNT;
			ID3D11UnorderedAccessView* outputs[D3D11_1_UAV_SLOT_COUNT]{};
			context->OMGetRenderTargetsAndUnorderedAccessViews(0, nullptr, nullptr, 0, uavCount, outputs);
			bool pixelOutputs = false;
			for (auto*& output : outputs) if (output) { pixelOutputs = true; output->Release(); output = nullptr; }
			if (pixelOutputs) return Fail(error, "Decal bridge PS UAV bindings are side effects");
			context->CSGetUnorderedAccessViews(0, uavCount, outputs);
			bool alias = false;
			for (auto* output : outputs) if (output) { alias = alias || Aliases(output, active->noSun.texture.Get()); output->Release(); }
			for (auto getter : resourceGetters) {
				ID3D11ShaderResourceView* sources[D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT]{};
				(context->*getter)(0, D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT, sources);
				for (auto* source : sources) if (source) { alias = alias || Aliases(source, active->noSun.texture.Get()); source->Release(); }
			}
			if (alias) return Fail(error, "Decal bridge counterfactual output aliases native inputs/UAV");
			Ptr<ID3D11BlendState> blend; float factor[4]{}; UINT sampleMask = 0;
			context->OMGetBlendState(&blend, factor, &sampleMask);
			if (blend) {
				Ptr<ID3D11BlendState1> extendedBlend;
				if (SUCCEEDED(blend.As(&extendedBlend))) {
					D3D11_BLEND_DESC1 extended{}; extendedBlend->GetDesc1(&extended);
					if (extended.RenderTarget[0].LogicOpEnable) return Fail(error, "Decal bridge logic-op blending unsupported");
				}
				D3D11_BLEND_DESC b{}; blend->GetDesc(&b);
				if (b.AlphaToCoverageEnable) return Fail(error, "Decal bridge alpha-to-coverage unsupported");
				const auto& target = b.RenderTarget[0];
				if (target.BlendEnable && (!RGBFactor(target.SrcBlend) || !RGBFactor(target.DestBlend) ||
					target.BlendOp < D3D11_BLEND_OP_ADD || target.BlendOp > D3D11_BLEND_OP_MAX))
					return Fail(error, "Decal bridge unsupported destination-alpha/dual-source/RGB blend");
			}
			Ptr<ID3D11PixelShader> pixel; context->PSGetShader(&pixel, nullptr, nullptr);
			if (!pixel || pixel.Get() != proof.pixelShader || !proof.pixelBytecode || !proof.pixelBytecodeSize)
				return Fail(error, "Decal bridge missing actual bound PS/DXBC identity proof");
			Ptr<ID3D11ShaderReflection> reflection;
			if (!Status(D3DReflect(proof.pixelBytecode, proof.pixelBytecodeSize, IID_ID3D11ShaderReflection,
				reinterpret_cast<void**>(reflection.GetAddressOf())), error, "Reflect actual native decal PS")) return false;
			D3D11_SHADER_DESC shader{};
			if (!Status(reflection->GetDesc(&shader), error, "Describe native decal PS")) return false;
			if (D3D11_SHVER_GET_TYPE(shader.Version) != D3D11_SHVER_PIXEL_SHADER) return Fail(error, "Decal bridge proof is not a pixel shader");
			for (UINT index = 0; index < shader.BoundResources; ++index) {
				D3D11_SHADER_INPUT_BIND_DESC binding{};
				if (!Status(reflection->GetResourceBindingDesc(index, &binding), error, "Inspect native decal PS resource")) return false;
				switch (binding.Type) {
				case D3D_SIT_CBUFFER: case D3D_SIT_TBUFFER: case D3D_SIT_TEXTURE: case D3D_SIT_SAMPLER:
				case D3D_SIT_STRUCTURED: case D3D_SIT_BYTEADDRESS: break;
				default: return Fail(error, "Decal bridge reflected PS UAV/side-effect resource");
				}
			}
			return true;
		}
		DrawResult Reject(std::string& error, const char* fallback)
		{
			qualified = false;
			if (error.empty()) error = fallback;
			if (qualificationReason.empty()) qualificationReason = error;
			return DrawResult::Rejected;
		}

	public:
		static constexpr uint64_t ObjectCharge = 4096;
		/** @brief Nominal snapshot payload + twelve unique texture/view/shader/state/query allowances. */
		static uint64_t RequiredBytes(UINT width, UINT height) noexcept
		{
			if (!width || !height || width > D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION || height > D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION) return 0;
			return uint64_t(width) * height * 4 + 12 * ObjectCharge;
		}
		/** @brief Fixed packaged shader path; override only for SDK/resource-provider hosts. */
		explicit Resources(std::wstring path = L"Data\\Shaders\\Common\\SurfaceCompositionBridge.hlsl") : shaderPath(std::move(path)) {}
		Resources(const Resources&) = delete;
		Resources& operator=(const Resources&) = delete;
		/** @brief Active + candidate-retirement nominal GPU charge, not driver physical residency. */
		uint64_t OwnedBytes() const noexcept { return (active && !active->retiring ? active->bytes : 0) + RetiredBytes(); }
		/** @brief All not-yet-completed retired allocations, including an invalidated active record. */
		uint64_t RetiredBytes() const noexcept
		{
			uint64_t bytes = active && active->retiring ? active->bytes : 0;
			for (const auto& plan : retired) bytes += plan->bytes;
			return bytes;
		}
		/** @brief Exact latest Prepare validity, never an old plan after failure. */
		bool Ready() const noexcept { return ready && active && !active->retiring && SUCCEEDED(active->device->GetDeviceRemovedReason()); }
		/** @brief Whether this decal window still has an exact mirrored diffuse-solar endpoint. */
		bool Qualified() const noexcept { return qualified; }
		/** @brief First rejected relevant draw; empty for a fully qualified window. */
		const std::string& QualificationReason() const noexcept { return qualificationReason; }
		/**
		 * @brief Pre-geometry all-or-nothing setup; matching frames compile/allocate nothing.
		 * @details Budget includes active+candidate+retired. Failure releases obsolete borrowed engine
		 * references, retains owned objects to EVENT and never writes any engine table or GPU target.
		 */
		bool Prepare(const Inputs& input, bool beforeGeometry, uint64_t maximumOwnedBytes, std::string& error) noexcept
		{
			error.clear();
			try {
				if (begun) return Fail(error, "Decal bridge Prepare during active decal window");
				ready = initialised = qualified = false; qualificationReason.clear();
				Plan identity;
				if (!beforeGeometry || !Describe(input, identity, error)) { Invalidate(); return error.empty() ? Fail(error, "Decal bridge Prepare requires pre-geometry window") : false; }
				const uint64_t resident = OwnedBytes();
				if (resident > maximumOwnedBytes) { Invalidate(); return Fail(error, "Decal bridge active+retired budget exceeded"); }
				if (active && Matches(*active, identity)) { ready = true; return true; }
				const uint64_t candidateBytes = RequiredBytes(identity.noSun.description.Width, identity.noSun.description.Height);
				if (candidateBytes > maximumOwnedBytes - resident) { Invalidate(); return Fail(error, "Decal bridge peak active+candidate+retired budget exceeded"); }
				if (active) retired.reserve(retired.size() + 1);
				auto candidate = std::make_unique<Plan>(std::move(identity)); candidate->bytes = candidateBytes;
				if (!Build(*candidate, error)) { Invalidate(); return false; }
				if (active) { Invalidate(); retired.push_back(std::move(active)); }
				active = std::move(candidate); ready = true;
				return true;
			} catch (const std::exception& failure) { error = failure.what(); }
			catch (...) { error = "Decal bridge preparation failed"; }
			Invalidate(); return false;
		}
		/** @brief Before Mesh colour: copy old native inverse AO via actual R16_UNORM conversion, full texture. */
		bool InitialiseNativeAO(std::string& error) noexcept
		{
			error.clear();
			try {
				if (!Usable(error) || initialised || begun) return error.empty() ? Fail(error, "Decal bridge AO stage repeated/out of order") : false;
				FixedPass(active->initialiseAO.Get(), active->nativeAO.target.Get(), active->noSun.source.Get(), false);
				initialised = Status(active->device->GetDeviceRemovedReason(), error, "Decal bridge AO initialise device removed");
				return initialised;
			} catch (const std::exception& failure) { error = failure.what(); }
			catch (...) { error = "Decal bridge AO initialise failed"; }
			return false;
		}
		/** @brief After Mesh colour: freeze R11 mask, clear only source inverse AO; all GPU aliases restored. */
		bool BeginDecals(std::string& error) noexcept
		{
			error.clear();
			try {
				if (!Usable(error) || !initialised || begun) return error.empty() ? Fail(error, "Decal bridge Begin requires one AO initialise") : false;
				{
					GPUParticlesMesh::NativeSurface::Bindings bindings(active->context.Get());
					active->context->CopyResource(active->snapshot.Get(), active->mask.texture.Get());
				}
				FixedPass(active->clearAO.Get(), active->nativeAO.target.Get(), active->snapshotSource.Get(), false);
				begun = qualified = Status(active->device->GetDeviceRemovedReason(), error, "Decal bridge Begin device removed");
				return begun;
			} catch (const std::exception& failure) { error = failure.what(); }
			catch (...) { error = "Decal bridge Begin failed"; }
			return false;
		}
		/**
		 * @brief Mirrors only a qualified actual RT0-main native draw; caller ALWAYS invokes original afterwards.
		 * @details The thunk must call the raw original draw, not Hooks, and must not mutate pipeline state.
		 * Shader/DXBC association and nonpixel side-effect proof belong to the caller. Only OM targets
		 * change here; N read/UAV aliases and all PS UAV side effects are refused rather than evicted.
		 */
		DrawResult MirrorDraw(ID3D11DeviceContext* context, const DrawProof& proof,
			void (*originalDraw)(void*), void* argument, std::string& error) noexcept
		{
			error.clear();
			try {
				if (!begun || !Ready()) return DrawResult::Skipped;
				if (context != active->context.Get()) return Reject(error, "Decal bridge draw context mismatch");
				struct TargetWindow {
					ID3D11DeviceContext* context;
					ID3D11RenderTargetView* targets[D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT]{};
					Ptr<ID3D11DepthStencilView> depth;
					bool changed = false;
					explicit TargetWindow(ID3D11DeviceContext* c) : context(c) { c->OMGetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, targets, &depth); }
					~TargetWindow() {
						if (changed) context->OMSetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, targets, depth.Get());
						for (auto* target : targets) if (target) target->Release();
					}
				} bindings(context);
				if (bindings.targets[0] != active->main.target.Get()) {
					for (auto* target : bindings.targets)
						if (Aliases(target, active->main.texture.Get())) return Reject(error, "Decal bridge main resource bound through unsupported view/slot");
					return DrawResult::Skipped; // A genuinely unrelated target cannot change the source F endpoint.
				}
				for (UINT slot = 1; slot < D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT; ++slot)
					if (Aliases(bindings.targets[slot], active->noSun.texture.Get())) return Reject(error, "Decal bridge original native outputs still alias counterfactual target");
				if (!qualified) return Reject(error, "Decal bridge already neutral for this frame");
				if (!originalDraw || !Eligible(context, proof, error)) return Reject(error, "Decal bridge missing original draw thunk");
				auto* endpoint = active->noSun.target.Get();
				bindings.changed = true;
				context->OMSetRenderTargets(1, &endpoint, bindings.depth.Get());
				originalDraw(argument);
				if (!Status(active->device->GetDeviceRemovedReason(), error, "Decal bridge mirrored draw device removed")) return Reject(error, "Decal bridge mirror failed");
				return DrawResult::Mirrored;
			} catch (const std::exception& failure) { error = failure.what(); }
			catch (...) { error = "Decal bridge mirror thunk failed"; }
			return Reject(error, "Decal bridge mirror failed");
		}
		/** @brief Restore frozen source RG only; revoked endpoint writes T=1 and returns false explicitly. */
		bool EndDecals(std::string& error) noexcept
		{
			error.clear();
			try {
				if (!Usable(error) || !begun) return error.empty() ? Fail(error, "Decal bridge End outside decal window") : false;
				FixedPass(qualified ? active->restoreSource.Get() : active->neutraliseSource.Get(), active->mask.target.Get(), active->snapshotSource.Get(), true);
				begun = false;
				if (!Status(active->device->GetDeviceRemovedReason(), error, "Decal bridge End device removed")) return false;
				if (!qualified) return Fail(error, qualificationReason.c_str());
				return true;
			} catch (const std::exception& failure) { error = failure.what(); }
			catch (...) { error = "Decal bridge End failed"; }
			begun = false; qualified = false; return false;
		}
		/** @brief Retire owned objects, release borrowed targets now; no renderer-table mutation. */
		bool Release(std::string& error) noexcept
		{
			error.clear();
			if (begun) return Fail(error, "Decal bridge Release requires EndDecals first");
			Invalidate(); return true;
		}
		/** @brief Nonblocking, no-Flush EVENT polling on each original immediate context. */
		void Poll() noexcept
		{
			std::erase_if(retired, [](const auto& plan) { return Complete(*plan); });
			if (active && active->retiring && Complete(*active)) active.reset();
		}
	};
}
