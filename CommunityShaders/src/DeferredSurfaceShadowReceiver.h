#pragma once

#include "Utils/D3D11ShaderMetadata.h"
#include <d3d11_1.h>
#include <d3d11shader.h>
#include <d3dcompiler.h>
#include <wrl/client.h>
#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstring>

/** @brief Render-thread evidence for native directional Sun t14.x, not a shadow renderer.
 *  A whole-resource native clear to one establishes neutral holes. Every subsequent Sun
 *  write must reconstruct from this receiver's exact depth and camera using the native
 *  Utility contract. IA coverage is deliberately NOT an authorization requirement.
 *  Native SetupTechnique/Geometry's parameter semantics remain an explicit engine boundary:
 *  we verify reflected layouts and the actual selected shader's own CB identities, not
 *  arbitrary bound buffers. No mapped pointer, diagnostic record or GPU readback is retained.
 */
namespace DeferredSurfaceShadowReceiver
{
	template<class T> using Ptr = Microsoft::WRL::ComPtr<T>;
	struct Generation
	{
		uint64_t mesh = 0, main = 0, shaders = 0, features = 0;
		bool operator==(const Generation&) const = default;
	};
	struct UtilityFlags { uint32_t renderDepth = 0, directional = 0, local = 0, filterMask = 0; };
	enum class ShaderType { Other, Utility, LightingOpaque };
	enum class DrawKind { Direct, Indexed, Instanced, IndexedInstanced, Auto, Indirect, IndexedIndirect };

	struct DrawMetadata
	{
		ShaderType type = ShaderType::Other;
		DrawKind kind = DrawKind::Direct;
		uint32_t elementCount = 0, instanceCount = 1, canonicalDescriptor = 0;
		UtilityFlags utility;
		const void* enginePixelEntry = nullptr;
		// Selected native/CS replacement, NOT necessarily enginePixelEntry->shader.
		ID3D11PixelShader* enginePixelShader = nullptr;
		ID3D11Buffer* technique = nullptr;
		ID3D11Buffer* geometry = nullptr;
	};
	struct FrameInputs
	{
		ID3D11Device* device = nullptr;
		ID3D11DeviceContext* context = nullptr;
		uint32_t rawFrame = 0;
		Generation generation;
		D3D11_VIEWPORT receiverViewport{};
		// All supplied exact views must already contain this frame's receivers (On and
		// successful early-Off). An anticipated later copy/min/blend is NOT evidence.
		std::array<ID3D11ShaderResourceView*, 3> onDepths{};
		uint32_t onDepthCount = 0;
		ID3D11Buffer* techniqueSnapshot = nullptr;  // Parent pre-budgeted DEFAULT CB, exactly 48 B.
		ID3D11Buffer* frameBuffer = nullptr;        // Canonical native b12, 720 B.
		ID3D11Buffer* sharedData = nullptr;         // Canonical CS b5.
		ID3D11Buffer* featureData = nullptr;        // Canonical CS b6.
		std::array<float, 180> camera{};           // Exact camera bytes used to produce receiver depth.
	};
	struct Result
	{
		uint32_t rawFrame = 0;
		Generation generation;
		Ptr<ID3D11ShaderResourceView> mask;
		Ptr<ID3D11Buffer> techniqueSnapshot;
		Ptr<ID3D11SamplerState> sampler14;
		Ptr<ID3D11Texture2D> maskTexture;
		D3D11_VIEWPORT viewport{};
		bool directionalSun = false;  // No authorization for local mask channels.
	};

	enum class PixelContract : uint32_t { None, DirectionalDepth, NativeLighting };
	inline constexpr GUID pixelContractKey{ 0x86a4d307, 0xbfa4, 0x4e4e, { 0x95, 0xc0, 0xa4, 0xe8, 0x64, 0x19, 0x28, 0x73 } };
	/** @brief Independently reflect real CreatePixelShader bytecode, never diagnostic private data. */
	inline void RegisterPixelShader(ID3D11PixelShader* shader, const void* bytes, size_t size) noexcept
	{
		if (!shader || !bytes || !size) return;
		Util::D3D11ShaderMetadata::Record metadata;
		if (!Util::D3D11ShaderMetadata::Query(shader, metadata)) {
			if (!Util::D3D11ShaderMetadata::Register(shader, bytes, size, Util::D3D11ShaderMetadata::Stage::Pixel)) return;
			if (!Util::D3D11ShaderMetadata::Query(shader, metadata)) return;
		}
		if (!metadata.writeFree || metadata.stage != Util::D3D11ShaderMetadata::Stage::Pixel) return;
		auto reflection = metadata.reflection;
		const auto resource = [&](const char* name, UINT slot, D3D_SHADER_INPUT_TYPE type, D3D_SRV_DIMENSION dimension) {
			D3D11_SHADER_INPUT_BIND_DESC value{};
			return SUCCEEDED(reflection->GetResourceBindingDescByName(name, &value)) && value.BindPoint == slot &&
				value.BindCount == 1 && value.Type == type && value.Dimension == dimension;
		};
		const auto variable = [&](const char* buffer, const char* name, UINT offset, UINT length) {
			D3D11_SHADER_VARIABLE_DESC value{};
			return SUCCEEDED(reflection->GetConstantBufferByName(buffer)->GetVariableByName(name)->GetDesc(&value)) &&
				value.StartOffset == offset && value.Size == length;
		};
		D3D11_SHADER_DESC description{};
		if (FAILED(reflection->GetDesc(&description))) return;
		for (UINT index = 0; index < description.BoundResources; ++index) {
			D3D11_SHADER_INPUT_BIND_DESC binding{};
			if (FAILED(reflection->GetResourceBindingDesc(index, &binding))) return;
			if (binding.Type != D3D_SIT_CBUFFER && binding.Type != D3D_SIT_TBUFFER && binding.Type != D3D_SIT_TEXTURE &&
				binding.Type != D3D_SIT_SAMPLER && binding.Type != D3D_SIT_STRUCTURED && binding.Type != D3D_SIT_BYTEADDRESS) return;
		}
		PixelContract contract = PixelContract::None;
		bool positionOnly = description.InputParameters == 1 && description.OutputParameters == 1;
		D3D11_SIGNATURE_PARAMETER_DESC input{}, output{};
		positionOnly &= SUCCEEDED(reflection->GetInputParameterDesc(0, &input)) && input.SystemValueType == D3D_NAME_POSITION;
		positionOnly &= SUCCEEDED(reflection->GetOutputParameterDesc(0, &output)) && output.SystemValueType == D3D_NAME_TARGET && output.SemanticIndex == 0;
		if (positionOnly && resource("TexDepthUtilitySampler", 2, D3D_SIT_TEXTURE, D3D_SRV_DIMENSION_TEXTURE2D) &&
			variable("PerTechnique", "VPOSOffset", 0, 16) &&
			variable("PerGeometry", "ShadowMapProj", 256, 144) &&
			variable("FrameBuffer::PerFrame", "FrameBuffer::CameraViewProjInverse", 512, 64)) {
			contract = PixelContract::DirectionalDepth;
		} else if (resource("TexShadowMaskSampler", 14, D3D_SIT_TEXTURE, D3D_SRV_DIMENSION_TEXTURE2D) &&
			resource("SampShadowMaskSampler", 14, D3D_SIT_SAMPLER, D3D_SRV_DIMENSION_UNKNOWN) &&
			variable("PerTechnique", "FogColor", 0, 16) && variable("PerTechnique", "ColourOutputClamp", 16, 16) &&
			variable("PerTechnique", "VPOSOffset", 32, 16)) {
			contract = PixelContract::NativeLighting;
		}
		shader->SetPrivateData(pixelContractKey, sizeof(contract), &contract);
	}

	class Tracker
	{
		struct Depth { Ptr<ID3D11ShaderResourceView> view; Ptr<ID3D11Texture2D> texture; DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN; };
		struct Clear { Ptr<ID3D11Texture2D> texture; Ptr<ID3D11RenderTargetView> view; bool neutral = false; };
		struct TechniqueUpload {
			Ptr<ID3D11Buffer> buffer;
			ID3D11DeviceContext* context = nullptr;
			uint32_t frame = 0;
			ShaderType type = ShaderType::Other;
			std::array<float, 4> positionOffset{};
		};
		std::array<TechniqueUpload, 16> techniqueUploads;
		uint32_t techniqueUploadCount = 0;
		UINT sceneWidth = 0, sceneHeight = 0;
		Ptr<ID3D11Device> device;
		Ptr<ID3D11DeviceContext> context;
		Ptr<ID3D11DeviceContext1> context1;
		Ptr<ID3D11Buffer> snapshot, frameBuffer, sharedData, featureData;
		std::array<Depth, 3> depths;
		std::array<Clear, 16> clears;
		uint32_t depthCount = 0, clearCount = 0, frame = 0;
		Generation generation;
		D3D11_VIEWPORT viewport{}, producerViewport{};
		std::array<float, 4> producerPositionOffset{};
		std::array<float, 180> camera{};
		DWORD ownerThread = 0;
		bool drawHooks = false, writeHooks = false, active = false, inShadowMasks = false, masksEnded = false;
		bool maskProved = false, captured = false, internalSnapshotCopy = false, cameraMapped = false;
		const char* failure = "inactive";
		Ptr<ID3D11RenderTargetView> maskTarget;
		Ptr<ID3D11Texture2D> maskTexture, reconstructionDepth;
		Ptr<ID3D11ShaderResourceView> maskSource;
		Ptr<ID3D11SamplerState> sampler;
		Ptr<ID3D11PixelShader> capturedPixel;
		Ptr<ID3D11Buffer> capturedTechnique;
		DXGI_FORMAT maskFormat = DXGI_FORMAT_UNKNOWN;

		// These two native provenance records survive EndFrame, unlike a frame lease.
		DrawMetadata nativeBinding;
		Ptr<ID3D11PixelShader> selectedPixel;
		Ptr<ID3D11Buffer> selectedTechnique, selectedGeometry;
		Ptr<ID3D11Buffer> uploadedCamera;
		ID3D11DeviceContext* uploadContext = nullptr;
		uint32_t uploadFrame = 0;
		std::array<float, 180> uploadedCameraBytes{};
		bool haveCameraUpload = false;

		bool Reject(const char* reason) noexcept
		{
			if (active) failure = reason;
			active = maskProved = captured = false;
			return false;
		}
		bool Owned(ID3D11DeviceChild* child) const noexcept
		{
			if (!child) return false;
			Ptr<ID3D11Device> actual; child->GetDevice(&actual);
			return actual.Get() == device.Get();
		}
		bool Current(ID3D11DeviceContext* current, uint32_t rawFrame) noexcept
		{
			if (!active) return false;
			if (!drawHooks || !writeHooks) return Reject("observation_hooks_incomplete");
			if (GetCurrentThreadId() != ownerThread) return Reject("foreign_thread");
			if (current != context.Get() || rawFrame != frame) return Reject("frame_or_context_changed");
			Ptr<ID3D11Device> actual; current->GetDevice(&actual);
			if (actual.Get() != device.Get() || FAILED(device->GetDeviceRemovedReason())) return Reject("device_changed_or_removed");
			return true;
		}
		static bool CameraEquivalent(const std::array<float, 180>& left, const std::array<float, 180>& right) noexcept
		{
			// Current camera matrices/origin and DR affect receiver reconstruction. Previous
			// camera motion and FrameParams (including gamma) do not authorize this mask.
			return std::memcmp(left.data(), right.data(), 64 * sizeof(float)) == 0 &&
				std::memcmp(left.data() + 80, right.data() + 80, 84 * sizeof(float)) == 0 &&
				std::memcmp(left.data() + 172, right.data() + 172, 2 * sizeof(float)) == 0 &&
				std::memcmp(left.data() + 176, right.data() + 176, 3 * sizeof(float)) == 0;
		}
		bool CameraCurrent() noexcept
		{
			if (cameraMapped || !haveCameraUpload || uploadContext != context.Get() || uploadedCamera.Get() != frameBuffer.Get() ||
				uploadFrame != frame || !CameraEquivalent(camera, uploadedCameraBytes)) return Reject("receiver_camera_or_upload_changed");
			return true;
		}
		static bool Near(float left, float right) noexcept
		{
			return std::isfinite(left) && std::isfinite(right) && std::abs(left - right) <= 1e-6f * std::max(1e-3f, std::abs(right));
		}
		bool PositionOffset(ID3D11Buffer* buffer, ShaderType type, UINT width, UINT height, std::array<float, 4>& value) const noexcept
		{
			if (!width || !height) return false;
			for (uint32_t index = 0; index < techniqueUploadCount; ++index) {
				const auto& upload = techniqueUploads[index];
				if (upload.buffer.Get() != buffer || upload.context != context.Get() || upload.frame != frame || upload.type != type) continue;
				value = upload.positionOffset;
				return Near(value[0], 1.0f / float(width)) && Near(value[1], 1.0f / float(height)) &&
					std::isfinite(value[2]) && std::isfinite(value[3]) && std::abs(value[2]) <= 1 && std::abs(value[3]) <= 1;
			}
			return false;
		}
		static bool ViewportEqual(const D3D11_VIEWPORT& a, const D3D11_VIEWPORT& b) noexcept
		{
			return a.TopLeftX == b.TopLeftX && a.TopLeftY == b.TopLeftY && a.Width == b.Width && a.Height == b.Height &&
				a.MinDepth == b.MinDepth && a.MaxDepth == b.MaxDepth;
		}
		bool BoundViewport() const noexcept
		{
			std::array<D3D11_VIEWPORT, D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE> ports{};
			UINT count = static_cast<UINT>(ports.size()); context->RSGetViewports(&count, ports.data());
			return count == 1 && ViewportEqual(ports[0], viewport);
		}
		static bool SingleTexture(const D3D11_TEXTURE2D_DESC& description) noexcept
		{
			return description.Width && description.Height && description.MipLevels == 1 && description.ArraySize == 1 &&
				description.SampleDesc.Count == 1 && description.SampleDesc.Quality == 0 &&
				description.Usage == D3D11_USAGE_DEFAULT && description.CPUAccessFlags == 0 && description.MiscFlags == 0;
		}
		static bool ViewportInBounds(const D3D11_VIEWPORT& port, const D3D11_TEXTURE2D_DESC& description) noexcept
		{
			return std::isfinite(port.TopLeftX) && std::isfinite(port.TopLeftY) && std::isfinite(port.Width) && std::isfinite(port.Height) &&
				port.TopLeftX >= 0 && port.TopLeftY >= 0 && port.Width > 0 && port.Height > 0 &&
				port.TopLeftX + port.Width <= float(description.Width) && port.TopLeftY + port.Height <= float(description.Height) && port.MinDepth == 0 && port.MaxDepth == 1;
		}
		bool FullTexture(const D3D11_TEXTURE2D_DESC& description) const noexcept
		{
			return SingleTexture(description) && ViewportInBounds(viewport, description);
		}
		static bool DepthFormat(DXGI_FORMAT resource, DXGI_FORMAT view) noexcept
		{
			return (resource == DXGI_FORMAT_R32_TYPELESS && view == DXGI_FORMAT_R32_FLOAT) ||
				(resource == DXGI_FORMAT_R24G8_TYPELESS && view == DXGI_FORMAT_R24_UNORM_X8_TYPELESS) ||
				(resource == DXGI_FORMAT_R16_TYPELESS && view == DXGI_FORMAT_R16_UNORM) ||
				(resource == DXGI_FORMAT_R32G8X24_TYPELESS && view == DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS) ||
				(resource == view && (view == DXGI_FORMAT_R32_FLOAT || view == DXGI_FORMAT_R16_UNORM));
		}
		static bool ColourFormat(DXGI_FORMAT format) noexcept
		{
			return format == DXGI_FORMAT_R8G8B8A8_UNORM || format == DXGI_FORMAT_R16G16B16A16_FLOAT ||
				format == DXGI_FORMAT_R32G32B32A32_FLOAT || format == DXGI_FORMAT_R8_UNORM || format == DXGI_FORMAT_R16_FLOAT || format == DXGI_FORMAT_R32_FLOAT;
		}
		bool DescribeSource(ID3D11ShaderResourceView* view, Ptr<ID3D11Texture2D>& texture, DXGI_FORMAT& format) const noexcept
		{
			if (!Owned(view)) return false;
			D3D11_SHADER_RESOURCE_VIEW_DESC description{}; view->GetDesc(&description);
			if (description.ViewDimension != D3D11_SRV_DIMENSION_TEXTURE2D || description.Texture2D.MostDetailedMip != 0 || description.Texture2D.MipLevels != 1) return false;
			Ptr<ID3D11Resource> raw; view->GetResource(&raw);
			if (FAILED(raw.As(&texture)) || !Owned(texture.Get())) return false;
			D3D11_TEXTURE2D_DESC resource{}; texture->GetDesc(&resource); format = description.Format;
			return SingleTexture(resource) && (resource.BindFlags & D3D11_BIND_SHADER_RESOURCE);
		}
		bool DescribeTarget(ID3D11RenderTargetView* view, Ptr<ID3D11Texture2D>& texture, DXGI_FORMAT& format) const noexcept
		{
			if (!Owned(view)) return false;
			D3D11_RENDER_TARGET_VIEW_DESC description{}; view->GetDesc(&description);
			if (description.ViewDimension != D3D11_RTV_DIMENSION_TEXTURE2D || description.Texture2D.MipSlice != 0 || !ColourFormat(description.Format)) return false;
			Ptr<ID3D11Resource> raw; view->GetResource(&raw);
			if (FAILED(raw.As(&texture)) || !Owned(texture.Get())) return false;
			D3D11_TEXTURE2D_DESC resource{}; texture->GetDesc(&resource); format = description.Format;
			return SingleTexture(resource) && resource.Format == format &&
				(resource.BindFlags & (D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE)) == (D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE);
		}
		bool Constant(ID3D11Buffer* buffer, UINT minimumBytes, bool exact = false) const noexcept
		{
			if (!Owned(buffer)) return false;
			D3D11_BUFFER_DESC desc{}; buffer->GetDesc(&desc);
			return desc.BindFlags == D3D11_BIND_CONSTANT_BUFFER && desc.ByteWidth >= minimumBytes && (!exact || desc.ByteWidth == minimumBytes) &&
				desc.ByteWidth % 16 == 0 && desc.ByteWidth <= D3D11_REQ_CONSTANT_BUFFER_ELEMENT_COUNT * 16 && desc.MiscFlags == 0 && desc.StructureByteStride == 0;
		}
		bool BoundConstant(UINT slot, ID3D11Buffer* expected, UINT minimum, bool exact = false) const noexcept
		{
			Ptr<ID3D11Buffer> buffer; context->PSGetConstantBuffers(slot, 1, &buffer);
			if (buffer.Get() != expected || !Constant(buffer.Get(), minimum, exact)) return false;
			if (context1) {
				Ptr<ID3D11Buffer> ranged; UINT first = 0, count = 0;
				context1->PSGetConstantBuffers1(slot, 1, &ranged, &first, &count);
				if (ranged.Get() != buffer.Get() || first != 0 || count < (minimum + 15) / 16) return false;
			}
			return true;
		}
		bool CanonicalConstants() noexcept
		{
			return CameraCurrent() && BoundConstant(12, frameBuffer.Get(), 720, true) &&
				BoundConstant(5, sharedData.Get(), 16) && BoundConstant(6, featureData.Get(), 16);
		}
		static bool NonzeroDirect(const DrawMetadata& draw) noexcept
		{
			return draw.kind != DrawKind::Auto && draw.kind != DrawKind::Indirect && draw.kind != DrawKind::IndexedIndirect && draw.elementCount > 0 && draw.instanceCount > 0;
		}
		static PixelContract Contract(ID3D11PixelShader* shader) noexcept
		{
			PixelContract contract = PixelContract::None; UINT size = sizeof(contract);
			if (!shader || FAILED(shader->GetPrivateData(pixelContractKey, &size, &contract)) || size != sizeof(contract)) return PixelContract::None;
			return contract;
		}
		bool NativePixel(const DrawMetadata& draw) const noexcept
		{
			Ptr<ID3D11PixelShader> actual; UINT classes = 0; context->PSGetShader(&actual, nullptr, &classes);
			return draw.enginePixelEntry && draw.enginePixelEntry == nativeBinding.enginePixelEntry &&
				draw.enginePixelShader == selectedPixel.Get() && actual.Get() == selectedPixel.Get() && !classes;
		}
		bool DepthSourceBound() noexcept
		{
			Ptr<ID3D11ShaderResourceView> view; context->PSGetShaderResources(2, 1, &view);
			Ptr<ID3D11Texture2D> texture; DXGI_FORMAT format{};
			if (!DescribeSource(view.Get(), texture, format)) return false;
			for (uint32_t index = 0; index < depthCount; ++index) {
				if (view.Get() == depths[index].view.Get() && texture.Get() == depths[index].texture.Get() && format == depths[index].format) {
					if (reconstructionDepth && reconstructionDepth.Get() != texture.Get()) return false;
					reconstructionDepth = texture; return true;
				}
			}
			return false;
		}
		bool UtilityResources(uint32_t filter, const DrawMetadata& draw) noexcept
		{
			if (!CanonicalConstants() || !BoundConstant(0, draw.technique, 80, true) || !BoundConstant(2, draw.geometry, 400, true)) return false;
			const UINT slot = filter == 0 ? 3u : 4u;
			Ptr<ID3D11ShaderResourceView> shadow; Ptr<ID3D11SamplerState> sampling, depthSampling;
			context->PSGetShaderResources(slot, 1, &shadow); context->PSGetSamplers(slot, 1, &sampling); context->PSGetSamplers(2, 1, &depthSampling);
			if (!Owned(shadow.Get()) || !Owned(sampling.Get()) || !Owned(depthSampling.Get())) return false;
			D3D11_SAMPLER_DESC samplerDescription{}; sampling->GetDesc(&samplerDescription);
			if (bool(D3D11_DECODE_IS_COMPARISON_FILTER(samplerDescription.Filter)) != (filter != 0)) return false;
			D3D11_SHADER_RESOURCE_VIEW_DESC description{}; shadow->GetDesc(&description);
			Ptr<ID3D11Resource> resource; Ptr<ID3D11Texture2D> texture; shadow->GetResource(&resource);
			if (FAILED(resource.As(&texture)) || !Owned(texture.Get())) return false;
			D3D11_TEXTURE2D_DESC desc{}; texture->GetDesc(&desc);
			return description.ViewDimension == D3D11_SRV_DIMENSION_TEXTURE2DARRAY && description.Texture2DArray.ArraySize >= 3 &&
				description.Texture2DArray.FirstArraySlice == 0 && description.Texture2DArray.MostDetailedMip == 0 &&
				description.Texture2DArray.MipLevels == 1 && desc.ArraySize >= 3 && desc.SampleDesc.Count == 1 && desc.MipLevels == 1;
		}
		bool RedWrite(UINT slot, D3D11_BLEND_DESC* description = nullptr) const noexcept
		{
			Ptr<ID3D11BlendState> blend; FLOAT factor[4]{}; UINT sampleMask = 0; context->OMGetBlendState(&blend, factor, &sampleMask);
			D3D11_BLEND_DESC desc{};
			if (blend) blend->GetDesc(&desc); else for (auto& target : desc.RenderTarget) target.RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
			if (description) *description = desc;
			return (desc.RenderTarget[desc.IndependentBlendEnable ? slot : 0].RenderTargetWriteMask & D3D11_COLOR_WRITE_ENABLE_RED) != 0;
		}
		Clear* FindClear(ID3D11Resource* resource) noexcept
		{
			for (uint32_t index = 0; index < clearCount; ++index) if (clears[index].texture.Get() == resource) return &clears[index];
			return nullptr;
		}
		void UnknownResourceWrite(ID3D11Resource* resource) noexcept
		{
			if (!resource || !active) return;
			if (resource == snapshot.Get() && internalSnapshotCopy) return;
			if (resource == maskTexture.Get() || resource == snapshot.Get() || resource == frameBuffer.Get() ||
				resource == selectedTechnique.Get() || resource == selectedGeometry.Get() || resource == sharedData.Get() || resource == featureData.Get())
				{ Reject("protected_resource_overwritten"); return; }
			if (!masksEnded) for (uint32_t index = 0; index < depthCount; ++index)
				if (resource == depths[index].texture.Get()) { Reject("receiver_depth_overwritten"); return; }
			if (auto* clear = FindClear(resource)) clear->neutral = false;
		}
		void ObserveUnorderedOutputs(bool compute) noexcept
		{
			std::array<ID3D11UnorderedAccessView*, D3D11_1_UAV_SLOT_COUNT> raw{};
			const UINT count = device->GetFeatureLevel() >= D3D_FEATURE_LEVEL_11_1 ? UINT(raw.size()) : D3D11_PS_CS_UAV_REGISTER_COUNT;
			if (compute) context->CSGetUnorderedAccessViews(0, count, raw.data());
			else context->OMGetRenderTargetsAndUnorderedAccessViews(0, nullptr, nullptr, 0, count, raw.data());
			for (UINT index = 0; index < count; ++index) {
				Ptr<ID3D11UnorderedAccessView> view; view.Attach(raw[index]);
				if (view) { Ptr<ID3D11Resource> resource; view->GetResource(&resource); UnknownResourceWrite(resource.Get()); }
			}
		}
		bool ObserveUtility(const DrawMetadata& draw, ID3D11RenderTargetView* target) noexcept
		{
			const auto& flags = draw.utility;
			if (!flags.renderDepth || !flags.directional || !flags.local || !flags.filterMask) return Reject("utility_flags_contract");
			const uint32_t descriptor = draw.canonicalDescriptor;
			if ((descriptor & (flags.renderDepth | flags.directional)) != (flags.renderDepth | flags.directional) ||
				(descriptor & ~(flags.renderDepth | flags.directional | flags.filterMask))) return Reject("utility_not_directional_depth");
			const uint32_t filter = (descriptor & flags.filterMask) >> std::countr_zero(flags.filterMask);
			if (filter != 0 && filter != 1 && filter != 2 && filter != 4 && filter != 8) return Reject("utility_filter_unsupported");
			if (!NonzeroDirect(draw)) return Reject("utility_empty_or_indirect_draw");
			if (!NativePixel(draw) || Contract(draw.enginePixelShader) != PixelContract::DirectionalDepth) return Reject("utility_native_ps_contract");
			if (!DepthSourceBound()) return Reject("utility_depth_not_receiver_whitelist");
			if (!UtilityResources(filter, draw)) return Reject("utility_native_cb_camera_or_shadow_inputs");
			Ptr<ID3D11Texture2D> texture; DXGI_FORMAT format{};
			if (!DescribeTarget(target, texture, format)) return Reject("utility_mask_view");
			D3D11_TEXTURE2D_DESC maskDescription{}; texture->GetDesc(&maskDescription);
			std::array<D3D11_VIEWPORT, D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE> ports{};
			UINT portCount = UINT(ports.size()); context->RSGetViewports(&portCount, ports.data());
			if (portCount != 1 || !ViewportInBounds(ports[0], maskDescription)) return Reject("utility_viewport_mismatch");
			std::array<float, 4> positionOffset{};
			if (!PositionOffset(draw.technique, ShaderType::Utility, maskDescription.Width, maskDescription.Height, positionOffset)) return Reject("utility_vpos_not_native_mask_uv");
			if (maskProved && (!ViewportEqual(ports[0], producerViewport) || positionOffset != producerPositionOffset)) return Reject("utility_reconstruction_uv_changed");
			producerViewport = ports[0]; producerPositionOffset = positionOffset;
			auto* clear = FindClear(texture.Get());
			if (!clear || !clear->neutral) return Reject("mask_not_whole_cleared_neutral");
			if (maskTexture && (texture.Get() != maskTexture.Get() || format != maskFormat)) return Reject("mask_identity_changed");
			D3D11_BLEND_DESC blend{};
			if (!RedWrite(0, &blend) || blend.RenderTarget[0].BlendEnable) return Reject("utility_sun_blend_unsupported");
			// Stencil, scissor, culling, alpha-to-coverage and sample masks may leave holes:
			// those pixels remain 1. Only writes, not complete geometric coverage, matter here.
			maskTarget = target; maskTexture = texture; maskFormat = format; maskProved = true;
			return true;
		}
		bool NativeOpaqueOutput() const noexcept
		{
			std::array<ID3D11RenderTargetView*, D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT> raw{};
			context->OMGetRenderTargets(UINT(raw.size()), raw.data(), nullptr);
			bool valid = true;
			for (auto* item : raw) {
				Ptr<ID3D11RenderTargetView> target; target.Attach(item);
				if (!Owned(target.Get())) { valid = false; continue; }
				Ptr<ID3D11Resource> resource; Ptr<ID3D11Texture2D> texture; target->GetResource(&resource);
				if (FAILED(resource.As(&texture)) || texture.Get() == maskTexture.Get()) { valid = false; continue; }
				D3D11_TEXTURE2D_DESC description{}; texture->GetDesc(&description); valid &= FullTexture(description);
			}
			D3D11_BLEND_DESC blend{};
			return valid && RedWrite(0, &blend) && !blend.RenderTarget[0].BlendEnable;
		}
		bool CaptureLighting(const DrawMetadata& draw) noexcept
		{
			if (!NativePixel(draw)) return true; // A custom Mesh/source PS is not a native entity.
			if (Contract(draw.enginePixelShader) != PixelContract::NativeLighting) return Reject("lighting_ps_contract");
			if (!NonzeroDirect(draw) || !NativeOpaqueOutput() || !BoundViewport()) return Reject("lighting_draw_window");
			if (!CanonicalConstants() || !BoundConstant(0, draw.technique, 48, true) || draw.technique == snapshot.Get()) return Reject("lighting_native_cb_or_camera");
			if (captured) return true; // Later native b0 objects cannot replace the first certified snapshot.
			std::array<float, 4> positionOffset{};
			if (!PositionOffset(draw.technique, ShaderType::LightingOpaque, sceneWidth, sceneHeight, positionOffset) ||
				!Near(camera[172] * positionOffset[2] + producerPositionOffset[2], 0) ||
				!Near(camera[173] * positionOffset[3] + producerPositionOffset[3], 0)) return Reject("lighting_vpos_not_producer_uv");
			Ptr<ID3D11ShaderResourceView> source; context->PSGetShaderResources(14, 1, &source);
			Ptr<ID3D11Texture2D> texture; DXGI_FORMAT format{};
			if (!DescribeSource(source.Get(), texture, format) || texture.Get() != maskTexture.Get() || format != maskFormat) return Reject("lighting_t14_mask_identity");
			Ptr<ID3D11SamplerState> sampling; context->PSGetSamplers(14, 1, &sampling);
			if (!Owned(sampling.Get())) return Reject("lighting_sampler14_missing");
			D3D11_SAMPLER_DESC description{}; sampling->GetDesc(&description);
			if (D3D11_DECODE_IS_COMPARISON_FILTER(description.Filter)) return Reject("lighting_sampler14_comparison");
			// Freeze once. A later native technique may own another 48B object. That object
			// neither replaces this snapshot nor invalidates the first proven capture.
			if (!captured) {
				internalSnapshotCopy = true; context->CopyResource(snapshot.Get(), draw.technique); internalSnapshotCopy = false;
				if (FAILED(device->GetDeviceRemovedReason())) return Reject("technique_copy_device_failure");
				maskSource = source; sampler = sampling; capturedPixel = draw.enginePixelShader; capturedTechnique = draw.technique; captured = true;
			}
			return true;
		}

	public:
		/** @brief Publish from the existing native/CS SetPixelShader bridge, at the actual selection. */
		void PublishNativeBinding(const DrawMetadata& binding) noexcept
		{
			nativeBinding = binding; selectedPixel = binding.enginePixelShader; selectedTechnique = binding.technique; selectedGeometry = binding.geometry;
		}
		/** @brief Construct a draw record only if the engine still names the published original entity. */
		DrawMetadata NativeDraw(const void* engineEntry, DrawKind kind, uint32_t elements, uint32_t instances = 1) const noexcept
		{
			DrawMetadata draw;
			if (engineEntry && engineEntry == nativeBinding.enginePixelEntry) draw = nativeBinding;
			draw.kind = kind; draw.elementCount = elements; draw.instanceCount = instances;
			return draw;
		}
		/** @brief Copy the existing native framebuffer Unmap cache immediately; retain no CPU pointer. */
		void PublishCameraUpload(ID3D11DeviceContext* current, uint32_t rawFrame, ID3D11Buffer* buffer, const void* bytes, size_t size) noexcept
		{
			if (!current || !buffer || !bytes || size != sizeof(uploadedCameraBytes)) { if (active) Reject("camera_upload_invalid"); return; }
			uploadedCamera = buffer; uploadContext = current; uploadFrame = rawFrame;
			std::memcpy(uploadedCameraBytes.data(), bytes, sizeof(uploadedCameraBytes)); haveCameraUpload = true; cameraMapped = false;
			if (active && Current(current, rawFrame)) CameraCurrent();
		}
		/** @brief BEFORE actual native Unmap, copy VPOS from the paired live engine constant group.
		 *  Callers prove the group's address matches the successful Map witness; no mapped pointer survives this call.
		 */
		void PublishTechniqueUpload(ID3D11DeviceContext* current, uint32_t rawFrame, const void* engineEntry, ID3D11Buffer* buffer, const void* bytes, size_t size) noexcept
		{
			if (!current || !buffer || !bytes || engineEntry != nativeBinding.enginePixelEntry || buffer != selectedTechnique.Get()) return;
			const auto type = nativeBinding.type;
			const size_t offset = type == ShaderType::Utility ? 0 : 32;
			if ((type != ShaderType::Utility || size != 80) && (type != ShaderType::LightingOpaque || size != 48)) return;
			TechniqueUpload* upload = nullptr;
			for (uint32_t index = 0; index < techniqueUploadCount; ++index) if (techniqueUploads[index].buffer.Get() == buffer) upload = &techniqueUploads[index];
			if (!upload) {
				if (techniqueUploadCount == techniqueUploads.size()) { if (active) Reject("native_technique_upload_capacity"); return; }
				upload = &techniqueUploads[techniqueUploadCount++];
			}
			upload->buffer = buffer; upload->context = current; upload->frame = rawFrame; upload->type = type;
			std::memcpy(upload->positionOffset.data(), static_cast<const uint8_t*>(bytes) + offset, 16);
		}
		/** @brief Entire base and present 11.1 write-hook coverage must be installed before BeginFrame. */
		void SetWriteHooksInstalled(bool complete) noexcept { writeHooks = complete; if (!complete && active) Reject("write_hooks_incomplete"); }
		/** @brief Publish the complete existing immediate-context draw hook set. */
		void SetDrawHooksInstalled(bool complete) noexcept { drawHooks = complete; if (!complete && active) Reject("draw_hooks_incomplete"); }
		/** @brief Installation evidence shared by every consumer that requires all seven immediate draw forms. */
		bool HasCompleteDrawHooks() const noexcept { return drawHooks; }
		/** @brief Cheap gate before metadata construction / D3D queries. */
		bool Active() const noexcept { return active; }
		/** @brief Explicit producer failure; cannot reopen within a frame. */
		void Invalidate() noexcept { if (active) Reject("external_producer_invalidated"); }
		/** @brief First rejection, or none while collecting. */
		const char* FailureReason() const noexcept { return failure; }
		/** @brief Release the frame lease, preserving only native shader/camera provenance records. */
		void EndFrame() noexcept
		{
			active = inShadowMasks = masksEnded = maskProved = captured = internalSnapshotCopy = false;
			failure = "inactive"; depthCount = clearCount = frame = 0; ownerThread = 0; generation = {}; viewport = {}; producerViewport = {}; producerPositionOffset = {}; camera = {}; sceneWidth = sceneHeight = 0;
			device.Reset(); context.Reset(); context1.Reset(); snapshot.Reset(); frameBuffer.Reset(); sharedData.Reset(); featureData.Reset();
			for (auto& depth : depths) depth = {};
			for (auto& clear : clears) clear = {};
			for (auto& upload : techniqueUploads) upload = {};
			techniqueUploadCount = 0;
			maskTarget.Reset(); maskTexture.Reset(); reconstructionDepth.Reset(); maskSource.Reset(); sampler.Reset(); capturedPixel.Reset(); capturedTechnique.Reset(); maskFormat = DXGI_FORMAT_UNKNOWN;
		}
		/** @brief Begin immediately before native shadowmasks, after successful receiver depth publication. */
		bool BeginFrame(const FrameInputs& inputs) noexcept
		{
			EndFrame(); active = true; failure = "none"; ownerThread = GetCurrentThreadId();
			if (!drawHooks || !writeHooks) return Reject("observation_hooks_incomplete");
			if (!inputs.device || !inputs.context || inputs.context->GetType() != D3D11_DEVICE_CONTEXT_IMMEDIATE) return Reject("invalid_device_or_context");
			device = inputs.device; context = inputs.context; frame = inputs.rawFrame; generation = inputs.generation; viewport = inputs.receiverViewport;
			context.As(&context1);
			if (!Current(inputs.context, inputs.rawFrame)) return false;
			if (!std::isfinite(viewport.Width) || !std::isfinite(viewport.Height) || viewport.Width <= 0 || viewport.Height <= 0 ||
				viewport.TopLeftX != 0 || viewport.TopLeftY != 0 || viewport.MinDepth != 0 || viewport.MaxDepth != 1) return Reject("receiver_viewport_unsupported");
			if (!Constant(inputs.techniqueSnapshot, 48, true)) return Reject("snapshot_not_48b_constant");
			D3D11_BUFFER_DESC description{}; inputs.techniqueSnapshot->GetDesc(&description);
			if (description.Usage != D3D11_USAGE_DEFAULT || description.CPUAccessFlags != 0) return Reject("snapshot_not_default");
			snapshot = inputs.techniqueSnapshot; frameBuffer = inputs.frameBuffer; sharedData = inputs.sharedData; featureData = inputs.featureData; camera = inputs.camera;
			if (!Constant(frameBuffer.Get(), 720, true) || !Constant(sharedData.Get(), 16) || !Constant(featureData.Get(), 16)) return Reject("canonical_cb_identity_missing");
			for (float value : camera) if (!std::isfinite(value)) return Reject("camera_not_finite");
			bool inverse = false; for (size_t index = 128; index < 144; ++index) inverse |= camera[index] != 0;
			if (!inverse || !CameraCurrent()) return Reject("camera_not_receiver_upload");
			if (!inputs.onDepthCount || inputs.onDepthCount > depths.size()) return Reject("receiver_depth_whitelist_empty");
			for (uint32_t index = 0; index < inputs.onDepthCount; ++index) {
				auto& depth = depths[index];
				if (!DescribeSource(inputs.onDepths[index], depth.texture, depth.format)) return Reject("receiver_depth_view_unsupported");
				D3D11_TEXTURE2D_DESC resource{}; depth.texture->GetDesc(&resource);
				if (!DepthFormat(resource.Format, depth.format) || !FullTexture(resource)) return Reject("receiver_depth_format_or_viewport");
				if (index == 0) { sceneWidth = resource.Width; sceneHeight = resource.Height; }
				if (resource.Width != sceneWidth || resource.Height != sceneHeight) return Reject("receiver_depth_extent_changed");
				depth.view = inputs.onDepths[index];
			}
			depthCount = inputs.onDepthCount;
			if (!Near(camera[172], viewport.Width / float(sceneWidth)) || !Near(camera[173], viewport.Height / float(sceneHeight)) ||
				!Near(camera[176] * camera[172], 1) || !Near(camera[177] * camera[173], 1) || camera[178] <= 0 || camera[178] > camera[172])
				return Reject("receiver_dynamic_resolution_contract");
			return true;
		}
		/** @brief Enter the actual Main_RenderShadowmasks; no synthetic replay or extra rendering. */
		bool BeginShadowMasks(ID3D11DeviceContext* current, uint32_t rawFrame) noexcept
		{
			if (!Current(current, rawFrame) || !CameraCurrent()) return false;
			if (inShadowMasks || masksEnded) return Reject("shadowmask_scope_reentered");
			inShadowMasks = true; return true;
		}
		/** @brief Close native production. Protected depth is no longer read after this boundary. */
		bool EndShadowMasks(ID3D11DeviceContext* current, uint32_t rawFrame) noexcept
		{
			if (!Current(current, rawFrame) || !CameraCurrent()) return false;
			if (!inShadowMasks) return Reject("shadowmask_scope_missing");
			inShadowMasks = false; masksEnded = true;
			return maskProved || Reject("directional_mask_not_proved");
		}
		/** @brief AFTER the actual full RTV clear. A typed base-mip single-slice view clears the whole texture. */
		void ObserveClearRenderTarget(ID3D11DeviceContext* current, uint32_t rawFrame, ID3D11RenderTargetView* view, const FLOAT colour[4]) noexcept
		{
			if (!Current(current, rawFrame)) return;
			Ptr<ID3D11Resource> raw; if (view) view->GetResource(&raw);
			UnknownResourceWrite(raw.Get());
			if (!active) return;
			if (!inShadowMasks) { UnknownResourceWrite(raw.Get()); return; }
			Ptr<ID3D11Texture2D> texture; DXGI_FORMAT format{};
			if (!DescribeTarget(view, texture, format)) { UnknownResourceWrite(raw.Get()); return; }
			auto* clear = FindClear(texture.Get());
			if (!clear) {
				if (clearCount == clears.size()) { Reject("clear_identity_capacity"); return; }
				clear = &clears[clearCount++]; clear->texture = texture;
			}
			clear->view = view; clear->neutral = colour && colour[0] == 1.0f;
		}
		/** @brief BEFORE any copy/update/resolve/discard/clear-UAV or other explicit destination write. */
		void ObserveWrite(ID3D11DeviceContext* current, uint32_t rawFrame, ID3D11Resource* resource) noexcept
		{
			if (Current(current, rawFrame)) UnknownResourceWrite(resource);
		}
		/** @brief BEFORE a CPU writable Map. Native framebuffer bytes are certified only by its existing Unmap cache. */
		void ObserveMapWrite(ID3D11DeviceContext* current, uint32_t rawFrame, ID3D11Resource* resource) noexcept
		{
			if (!Current(current, rawFrame)) return;
			for (auto& upload : techniqueUploads) if (upload.buffer.Get() == resource) upload.context = nullptr;
			if (resource == frameBuffer.Get()) cameraMapped = true;
			else if (resource == selectedTechnique.Get() || resource == selectedGeometry.Get() || resource == sharedData.Get() || resource == featureData.Get()) {
				// Native engine/CS CPU uploads to their own exact CBs are the declared setup
				// boundary. GPU/copy/update writes still revoke through ObserveWrite.
			} else UnknownResourceWrite(resource);
		}
		/** @brief BEFORE direct/indirect CS dispatch, inspect every device-supported actual UAV destination. */
		void ObserveDispatch(ID3D11DeviceContext* current, uint32_t rawFrame) noexcept
		{
			if (Current(current, rawFrame)) ObserveUnorderedOutputs(true);
		}
		/** @brief Command lists / unknown context-state execution cannot establish a transparent write history. */
		void UnknownCommands(ID3D11DeviceContext* current, uint32_t rawFrame) noexcept
		{
			if (Current(current, rawFrame)) Reject("unknown_command_execution");
		}
		/** @brief BEFORE every actual draw: reject unknown Sun writes, observe depth and OM UAV mutations. */
		void ObserveDraw(ID3D11DeviceContext* current, uint32_t rawFrame, const DrawMetadata& draw) noexcept
		{
			if (!Current(current, rawFrame)) return;
			ObserveUnorderedOutputs(false); if (!active) return;
			Ptr<ID3D11DepthStencilView> depth; std::array<ID3D11RenderTargetView*, 8> raw{};
			context->OMGetRenderTargets(UINT(raw.size()), raw.data(), &depth);
			std::array<Ptr<ID3D11RenderTargetView>, 8> targets;
			for (size_t index = 0; index < raw.size(); ++index) targets[index].Attach(raw[index]);
			if (depth && !masksEnded) {
				Ptr<ID3D11DepthStencilState> state; UINT stencil = 0; context->OMGetDepthStencilState(&state, &stencil);
				D3D11_DEPTH_STENCIL_DESC description{};
				if (state) state->GetDesc(&description); else { description.DepthEnable = TRUE; description.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ALL; }
				if (description.DepthEnable && description.DepthWriteMask != D3D11_DEPTH_WRITE_MASK_ZERO) {
					Ptr<ID3D11Resource> resource; depth->GetResource(&resource); UnknownResourceWrite(resource.Get());
				}
			}
			if (!active) return;
			bool directional = false;
			for (UINT slot = 0; slot < targets.size(); ++slot) {
				if (!targets[slot] || !RedWrite(slot)) continue;
				Ptr<ID3D11Resource> resource; targets[slot]->GetResource(&resource);
				if (resource.Get() != maskTexture.Get() && !FindClear(resource.Get())) { UnknownResourceWrite(resource.Get()); continue; }
				if (inShadowMasks && slot == 0 && draw.type == ShaderType::Utility) {
					directional = true; ObserveUtility(draw, targets[slot].Get());
				} else UnknownResourceWrite(resource.Get());
			}
			// A directional attempt without a prior clear must fail explicitly, not quietly
			// become a reusable background mask. Local R-disabled draws never authorize Sun.
			if (active && inShadowMasks && !directional && draw.type == ShaderType::Utility &&
				(draw.canonicalDescriptor & draw.utility.directional) && targets[0] && RedWrite(0)) ObserveUtility(draw, targets[0].Get());
			if (active && !inShadowMasks && masksEnded && maskProved && draw.type == ShaderType::LightingOpaque) CaptureLighting(draw);
		}
		/** @brief Return the exact FIRST proven native snapshot, not whatever b0 a later technique bound.
		 *  Requires current receiver viewport/camera and intact mask/snapshot write history.
		 *  Caller binds result.mask/result.sampler14/result.techniqueSnapshot together and never
		 *  substitutes current b0. A failed query clears all output authorization.
		 */
		bool Query(ID3D11DeviceContext* current, uint32_t rawFrame, const Generation& expected, Result& result) noexcept
		{
			result = {};
			if (!Current(current, rawFrame) || !CameraCurrent()) return false;
			if (!(expected == generation)) return Reject("query_generation_mismatch");
			if (inShadowMasks || !masksEnded || !maskProved || !captured) return false;
			if (!BoundViewport()) return Reject("query_viewport_mismatch");
			result.rawFrame = frame; result.generation = generation; result.viewport = viewport;
			result.mask = maskSource; result.techniqueSnapshot = snapshot; result.sampler14 = sampler; result.maskTexture = maskTexture; result.directionalSun = true;
			return true;
		}
	};
}
