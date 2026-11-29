// Standalone D3D11 WARP/debug-layer test of the production header, not an engine simulation.
#include <d3d11.h>
#include <d3d11sdklayers.h>
#include <d3dcompiler.h>
#include <winrt/base.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>
#include <GPUParticlesMeshOpaqueDepth.h>

namespace NamingFixture
{
	std::vector<std::string> calls;
}
namespace Util
{
	// Test-only link boundary: SDK's named GUID, no duplicated GUID definition.
	// The canonical engine Utils/D3D.cpp is NOT executed by this standalone probe.
	void SetResourceName(ID3D11DeviceChild* resource, const char* format, ...)
	{
		if (!resource) return;
		char name[1024]{};
		va_list arguments;
		va_start(arguments, format);
		std::vsnprintf(name, sizeof(name), format, arguments);
		va_end(arguments);
		const HRESULT status = resource->SetPrivateData(WKPDID_D3DDebugObjectName, static_cast<UINT>(std::strlen(name)), name);
		if (FAILED(status)) throw std::runtime_error("SDK naming fixture failed");
		NamingFixture::calls.emplace_back(name);
	}
}

namespace
{
	using GPUParticlesMesh::Opaque::DepthResources;
	using winrt::com_ptr;
	constexpr uint64_t LargeBudget = 256ull * 1024 * 1024;
	constexpr uint64_t ObjectCharge = 4096; // Independent expected logical accounting policy.
	std::ofstream assertions, measurements;
	std::string currentCase;
	size_t checks = 0, cases = 0;
	struct AssertionFailure : std::runtime_error { using std::runtime_error::runtime_error; };
	std::string Csv(const std::string& value)
	{
		std::string quoted = "\"";
		for (char character : value) { quoted += character; if (character == '"') quoted += '"'; }
		return quoted + '"';
	}
	void Check(bool condition, const std::string& name)
	{
		++checks;
		assertions << Csv(currentCase) << ',' << Csv(name) << ',' << (condition ? 1 : 0) << '\n';
		assertions.flush();
		if (!condition) throw AssertionFailure(name);
	}
	void Case(const std::string& name) { currentCase = name; ++cases; }
	void Hr(HRESULT status, const char* operation)
	{
		if (FAILED(status)) {
			char message[200]{};
			std::snprintf(message, sizeof(message), "%s HRESULT=0x%08lX", operation, static_cast<unsigned long>(status));
			throw std::runtime_error(message);
		}
	}
	struct Device
	{
		com_ptr<ID3D11Device> device;
		com_ptr<ID3D11DeviceContext> context;
		com_ptr<ID3D11InfoQueue> messages;
		Device()
		{
			const D3D_FEATURE_LEVEL requested[] = { D3D_FEATURE_LEVEL_11_0 };
			D3D_FEATURE_LEVEL obtained{};
			Hr(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, D3D11_CREATE_DEVICE_DEBUG,
				requested, 1, D3D11_SDK_VERSION, device.put(), &obtained, context.put()), "D3D11CreateDevice WARP DEBUG (required)");
			if (obtained != D3D_FEATURE_LEVEL_11_0) throw std::runtime_error("WARP feature level 11_0 required");
			messages = device.as<ID3D11InfoQueue>();
		}
	};
	struct Format
	{
		DXGI_FORMAT texture, depth, shader;
		uint32_t pixelBytes;
		const char* name;
	};
	constexpr Format Formats[] = {
		{ DXGI_FORMAT_R24G8_TYPELESS, DXGI_FORMAT_D24_UNORM_S8_UINT, DXGI_FORMAT_R24_UNORM_X8_TYPELESS, 4, "D24S8" },
		{ DXGI_FORMAT_R16_TYPELESS, DXGI_FORMAT_D16_UNORM, DXGI_FORMAT_R16_UNORM, 2, "D16" },
		{ DXGI_FORMAT_R32_TYPELESS, DXGI_FORMAT_D32_FLOAT, DXGI_FORMAT_R32_FLOAT, 4, "D32" },
		{ DXGI_FORMAT_R32G8X24_TYPELESS, DXGI_FORMAT_D32_FLOAT_S8X24_UINT, DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS, 8, "D32S8" }
	};
	struct Depth
	{
		com_ptr<ID3D11Texture2D> texture;
		com_ptr<ID3D11DepthStencilView> writable, source;
		com_ptr<ID3D11ShaderResourceView> shader;
		Format format;
		Depth(Device& gpu, uint32_t size, Format layout = Formats[0], uint32_t mips = 1, uint32_t array = 1,
			uint32_t selectedMip = 0, uint32_t samples = 1, bool readOnly = true, bool typed = false) : format(layout)
		{
			D3D11_TEXTURE2D_DESC description{};
			description.Width = description.Height = size;
			description.MipLevels = mips;
			description.ArraySize = array;
			description.Format = typed ? layout.depth : layout.texture;
			description.SampleDesc.Count = samples;
			description.Usage = D3D11_USAGE_DEFAULT;
			description.BindFlags = D3D11_BIND_DEPTH_STENCIL | ((!typed && samples == 1) ? D3D11_BIND_SHADER_RESOURCE : 0);
			Hr(gpu.device->CreateTexture2D(&description, nullptr, texture.put()), "fixture depth texture");
			Util::SetResourceName(texture.get(), "Probe::SourceDepth %s", layout.name);
			D3D11_DEPTH_STENCIL_VIEW_DESC view{};
			view.Format = layout.depth;
			if (samples > 1) view.ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2DMS;
			else if (array > 1) {
				view.ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2DARRAY;
				view.Texture2DArray.MipSlice = selectedMip;
				view.Texture2DArray.FirstArraySlice = 1;
				view.Texture2DArray.ArraySize = 1;
			} else { view.ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2D; view.Texture2D.MipSlice = selectedMip; }
			Hr(gpu.device->CreateDepthStencilView(texture.get(), &view, writable.put()), "fixture writable depth view");
			Util::SetResourceName(writable.get(), "Probe::WritableSource DSV");
			const bool stencil = layout.depth == DXGI_FORMAT_D24_UNORM_S8_UINT || layout.depth == DXGI_FORMAT_D32_FLOAT_S8X24_UINT;
			view.Flags = readOnly ? D3D11_DSV_READ_ONLY_DEPTH | (stencil ? D3D11_DSV_READ_ONLY_STENCIL : 0) : 0;
			Hr(gpu.device->CreateDepthStencilView(texture.get(), &view, source.put()), "fixture source depth view");
			Util::SetResourceName(source.get(), "Probe::Source DSV");
			if (!typed && samples == 1 && mips == 1 && array == 1) {
				D3D11_SHADER_RESOURCE_VIEW_DESC shaderView{};
				shaderView.Format = layout.shader;
				shaderView.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
				shaderView.Texture2D.MipLevels = 1;
				Hr(gpu.device->CreateShaderResourceView(texture.get(), &shaderView, shader.put()), "fixture depth SRV");
				Util::SetResourceName(shader.get(), "Probe::Source SRV");
			}
		}
		void Clear(Device& gpu, float value, uint8_t stencil = 0x59) const
		{
			const bool hasStencil = format.depth == DXGI_FORMAT_D24_UNORM_S8_UINT || format.depth == DXGI_FORMAT_D32_FLOAT_S8X24_UINT;
			gpu.context->ClearDepthStencilView(writable.get(), D3D11_CLEAR_DEPTH | (hasStencil ? D3D11_CLEAR_STENCIL : 0), value, stencil);
		}
	};
	struct Target
	{
		com_ptr<ID3D11Texture2D> texture;
		com_ptr<ID3D11RenderTargetView> view;
		uint32_t size;
		Target(Device& gpu, uint32_t extent, uint32_t mips = 1, uint32_t array = 1, uint32_t selectedMip = 0, uint32_t samples = 1) : size(extent)
		{
			D3D11_TEXTURE2D_DESC description{};
			description.Width = description.Height = extent;
			description.MipLevels = mips;
			description.ArraySize = array;
			description.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
			description.SampleDesc.Count = samples;
			description.Usage = D3D11_USAGE_DEFAULT;
			description.BindFlags = D3D11_BIND_RENDER_TARGET;
			Hr(gpu.device->CreateTexture2D(&description, nullptr, texture.put()), "fixture target texture");
			Util::SetResourceName(texture.get(), "Probe::Target");
			D3D11_RENDER_TARGET_VIEW_DESC target{};
			target.Format = description.Format;
			if (samples > 1) target.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2DMS;
			else if (array > 1) {
				target.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2DARRAY;
				target.Texture2DArray.MipSlice = selectedMip;
				target.Texture2DArray.FirstArraySlice = 1;
				target.Texture2DArray.ArraySize = 1;
			} else { target.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D; target.Texture2D.MipSlice = selectedMip; }
			Hr(gpu.device->CreateRenderTargetView(texture.get(), &target, view.put()), "fixture target view");
			Util::SetResourceName(view.get(), "Probe::Target RTV");
		}
	};
	com_ptr<ID3D11Texture2D> Texture(ID3D11DepthStencilView* view)
	{
		com_ptr<ID3D11Resource> resource;
		view->GetResource(resource.put());
		return resource.as<ID3D11Texture2D>();
	}
	std::vector<uint8_t> Read(Device& gpu, ID3D11Texture2D* texture, uint32_t pixelBytes)
	{
		D3D11_TEXTURE2D_DESC description{};
		texture->GetDesc(&description);
		if (description.MipLevels != 1 || description.ArraySize != 1 || description.SampleDesc.Count != 1)
			throw std::runtime_error("test readback only supports one non-MSAA surface");
		description.Usage = D3D11_USAGE_STAGING;
		description.BindFlags = 0;
		description.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
		description.MiscFlags = 0;
		com_ptr<ID3D11Texture2D> staging;
		Hr(gpu.device->CreateTexture2D(&description, nullptr, staging.put()), "test-only staging texture");
		Util::SetResourceName(staging.get(), "Probe::Readback (test only)");
		gpu.context->CopyResource(staging.get(), texture);
		D3D11_MAPPED_SUBRESOURCE mapping{};
		Hr(gpu.context->Map(staging.get(), 0, D3D11_MAP_READ, 0, &mapping), "test-only blocking readback");
		const size_t rowBytes = size_t(description.Width) * pixelBytes;
		std::vector<uint8_t> bytes(rowBytes * description.Height);
		for (uint32_t row = 0; row < description.Height; ++row)
			std::memcpy(bytes.data() + row * rowBytes, static_cast<const uint8_t*>(mapping.pData) + size_t(row) * mapping.RowPitch, rowBytes);
		gpu.context->Unmap(staging.get(), 0);
		return bytes;
	}
	uint64_t Hash(const std::vector<uint8_t>& bytes)
	{
		uint64_t hash = 14695981039346656037ull;
		for (auto byte : bytes) { hash ^= byte; hash *= 1099511628211ull; }
		return hash;
	}
	float DepthValue(const uint8_t* bytes, Format format)
	{
		if (format.depth == DXGI_FORMAT_D16_UNORM) { uint16_t value; std::memcpy(&value, bytes, 2); return float(value) / 65535.0f; }
		if (format.depth == DXGI_FORMAT_D24_UNORM_S8_UINT) { uint32_t value; std::memcpy(&value, bytes, 4); return float(value & 0xffffffu) / 16777215.0f; }
		float value;
		std::memcpy(&value, bytes, 4);
		return value;
	}
	uint8_t StencilValue(const uint8_t* bytes, Format format)
	{
		if (format.depth == DXGI_FORMAT_D24_UNORM_S8_UINT) return bytes[3];
		if (format.depth == DXGI_FORMAT_D32_FLOAT_S8X24_UINT) return bytes[4];
		return 0;
	}
	void ExpectDepth(Device& gpu, ID3D11DepthStencilView* view, Format format, float expected, uint8_t stencil, const char* name)
	{
		Check(view != nullptr, std::string(name) + "-view-present");
		const auto bytes = Read(gpu, Texture(view).get(), format.pixelBytes);
		bool good = true;
		const float tolerance = format.pixelBytes == 2 ? 2e-5f : 2e-7f;
		for (size_t pixel = 0; pixel < bytes.size(); pixel += format.pixelBytes)
			good = good && std::abs(DepthValue(bytes.data() + pixel, format) - expected) <= tolerance && StencilValue(bytes.data() + pixel, format) == stencil;
		measurements << Csv(currentCase) << ',' << Csv(name) << ",depth," << expected << ',' << DepthValue(bytes.data(), format) << ',' << Hash(bytes) << '\n';
		Check(good, name);
	}
	bool Begin(DepthResources& owner, Device& gpu, Depth& depth, Target& target, bool scene = true,
		D3D11_COMPARISON_FUNC comparison = D3D11_COMPARISON_LESS_EQUAL, uint64_t budget = LargeBudget)
	{
		std::string error;
		const bool result = owner.Begin(gpu.device.get(), gpu.context.get(), depth.source.get(), target.view.get(), scene, comparison, budget, error);
		measurements << Csv(currentCase) << ",Begin," << (result ? "success" : Csv(error)) << ',' << budget << ',' << owner.ResidentBytes() << ",0\n";
		Check(result == error.empty(), "begin-result-error-consistent");
		return result;
	}
	struct Bindings
	{
		com_ptr<ID3D11RenderTargetView> target;
		com_ptr<ID3D11DepthStencilView> depth;
		com_ptr<ID3D11DepthStencilState> state;
		com_ptr<ID3D11BlendState> blend;
		com_ptr<ID3D11ShaderResourceView> shader;
		UINT stencil = 0, mask = 0, viewportCount = 1;
		std::array<float, 4> factors{};
		D3D11_VIEWPORT viewport{};
		explicit Bindings(Device& gpu)
		{
			gpu.context->OMGetRenderTargets(1, target.put(), depth.put());
			gpu.context->OMGetDepthStencilState(state.put(), &stencil);
			gpu.context->OMGetBlendState(blend.put(), factors.data(), &mask);
			gpu.context->PSGetShaderResources(7, 1, shader.put());
			gpu.context->RSGetViewports(&viewportCount, &viewport);
		}
		bool operator==(const Bindings& other) const
		{
			return target == other.target && depth == other.depth && state == other.state && blend == other.blend && shader == other.shader &&
				stencil == other.stencil && mask == other.mask && factors == other.factors && viewportCount == other.viewportCount &&
				std::memcmp(&viewport, &other.viewport, sizeof(viewport)) == 0;
		}
	};
	struct Renderer
	{
		com_ptr<ID3D11VertexShader> vertex;
		com_ptr<ID3D11PixelShader> pixel;
		com_ptr<ID3D11Buffer> constants;
		com_ptr<ID3D11RasterizerState> rasterizer;
		com_ptr<ID3D11DepthStencilState> legacyDepth;
		com_ptr<ID3D11BlendState> legacyBlend;
		Renderer(Device& gpu)
		{
			const char* shader = R"(
cbuffer DrawData : register(b0) { float4 parameters; float4 firstColor; float4 secondColor; };
struct Varying { float4 position : SV_POSITION; nointerpolation float4 color : COLOR0; };
Varying VS(uint vertex : SV_VertexID, uint instance : SV_InstanceID) {
    uint layer = parameters.z != 0 ? instance : vertex / 3;
    float2 corners[3] = { float2(-1,-1), float2(-1,3), float2(3,-1) };
    Varying output; output.position = float4(corners[vertex % 3], layer == 0 ? parameters.x : parameters.y, 1);
    output.color = layer == 0 ? firstColor : secondColor; return output;
}
float4 PS(Varying input) : SV_TARGET { return input.color; }
)";
			com_ptr<ID3DBlob> vertexCode, pixelCode, errors;
			Hr(D3DCompile(shader, std::strlen(shader), "mesh_opaque_depth_fixture", nullptr, nullptr, "VS", "vs_5_0", D3DCOMPILE_WARNINGS_ARE_ERRORS, 0, vertexCode.put(), errors.put()), "fixture VS compile");
			errors = nullptr;
			Hr(D3DCompile(shader, std::strlen(shader), "mesh_opaque_depth_fixture", nullptr, nullptr, "PS", "ps_5_0", D3DCOMPILE_WARNINGS_ARE_ERRORS, 0, pixelCode.put(), errors.put()), "fixture PS compile");
			Hr(gpu.device->CreateVertexShader(vertexCode->GetBufferPointer(), vertexCode->GetBufferSize(), nullptr, vertex.put()), "fixture vertex shader");
			Hr(gpu.device->CreatePixelShader(pixelCode->GetBufferPointer(), pixelCode->GetBufferSize(), nullptr, pixel.put()), "fixture pixel shader");
			Util::SetResourceName(vertex.get(), "Probe::VertexShader");
			Util::SetResourceName(pixel.get(), "Probe::PixelShader");
			D3D11_BUFFER_DESC description{};
			description.ByteWidth = 48;
			description.Usage = D3D11_USAGE_DEFAULT;
			description.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
			Hr(gpu.device->CreateBuffer(&description, nullptr, constants.put()), "fixture draw constants");
			Util::SetResourceName(constants.get(), "Probe::Constants");
			D3D11_RASTERIZER_DESC raster{};
			raster.FillMode = D3D11_FILL_SOLID;
			raster.CullMode = D3D11_CULL_NONE;
			raster.DepthClipEnable = TRUE;
			Hr(gpu.device->CreateRasterizerState(&raster, rasterizer.put()), "fixture rasterizer");
			Util::SetResourceName(rasterizer.get(), "Probe::Rasterizer");
			D3D11_DEPTH_STENCIL_DESC depth{};
			depth.DepthEnable = TRUE;
			depth.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO;
			depth.DepthFunc = D3D11_COMPARISON_LESS_EQUAL;
			Hr(gpu.device->CreateDepthStencilState(&depth, legacyDepth.put()), "fixture legacy depth state");
			Util::SetResourceName(legacyDepth.get(), "Probe::LegacyZeroWrite State");
			D3D11_BLEND_DESC blend{};
			auto& channel = blend.RenderTarget[0];
			channel.BlendEnable = TRUE;
			channel.SrcBlend = D3D11_BLEND_SRC_ALPHA;
			channel.DestBlend = D3D11_BLEND_INV_SRC_ALPHA;
			channel.BlendOp = D3D11_BLEND_OP_ADD;
			channel.SrcBlendAlpha = D3D11_BLEND_ONE;
			channel.DestBlendAlpha = D3D11_BLEND_ZERO;
			channel.BlendOpAlpha = D3D11_BLEND_OP_ADD;
			channel.RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
			Hr(gpu.device->CreateBlendState(&blend, legacyBlend.put()), "fixture legacy alpha blend");
			Util::SetResourceName(legacyBlend.get(), "Probe::LegacyAlpha Blend");
		}
		std::array<uint8_t, 4> Draw(Device& gpu, Target& target, ID3D11DepthStencilView* depth,
			ID3D11DepthStencilState* state, ID3D11BlendState* blend, float first, float second, bool instances = false,
			bool reverse = false, bool oneTriangle = false)
		{
			struct DrawData { std::array<float, 4> parameters, firstColor, secondColor; };
			const std::array<float, 4> red{ 1, 0, 0, .5f }, green{ 0, 1, 0, .5f }, blue{ 0, 0, 1, 1 };
			const DrawData data{ { first, second, instances ? 1.0f : 0.0f, 0 }, reverse ? green : red, reverse ? red : green };
			gpu.context->UpdateSubresource(constants.get(), 0, nullptr, &data, 0, 0);
			gpu.context->ClearRenderTargetView(target.view.get(), blue.data());
			auto* renderTarget = target.view.get();
			gpu.context->OMSetRenderTargets(1, &renderTarget, depth);
			gpu.context->OMSetDepthStencilState(state, 0);
			gpu.context->OMSetBlendState(blend, nullptr, UINT32_MAX);
			gpu.context->RSSetState(rasterizer.get());
			const D3D11_VIEWPORT viewport{ 0, 0, float(target.size), float(target.size), 0, 1 };
			gpu.context->RSSetViewports(1, &viewport);
			gpu.context->IASetInputLayout(nullptr);
			gpu.context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
			gpu.context->VSSetShader(vertex.get(), nullptr, 0);
			gpu.context->PSSetShader(pixel.get(), nullptr, 0);
			auto* buffer = constants.get();
			gpu.context->VSSetConstantBuffers(0, 1, &buffer);
			if (instances) gpu.context->DrawInstanced(3, 2, 0, 0);
			else gpu.context->Draw(oneTriangle ? 3 : 6, 0);
			gpu.context->OMSetRenderTargets(0, nullptr, nullptr); // Destination unbound before the next Begin.
			const auto image = Read(gpu, target.texture.get(), 4);
			const size_t center = (size_t(target.size / 2) * target.size + target.size / 2) * 4;
			return { image[center], image[center + 1], image[center + 2], image[center + 3] };
		}
	};
	void Red(const std::array<uint8_t, 4>& color, const char* assertion)
	{
		measurements << Csv(currentCase) << ',' << Csv(assertion) << ",rgba,255," << unsigned(color[0]) << ',' << unsigned(color[1]) << '\n';
		Check(color[0] == 255 && color[1] == 0 && color[2] == 0 && std::abs(int(color[3]) - 128) <= 1, assertion);
	}
	void TestCopyAndDraw(Device& gpu, Renderer& renderer)
	{
		Case("copy-bindings-refresh-and-real-depth-write");
		Depth source(gpu, 16);
		Target target(gpu, 16);
		source.Clear(gpu, .625f);
		DepthResources owner;
		Check(owner.ResidentBytes() == 0 && !owner.View(true) && !owner.View(false) && !owner.WriteState() && !owner.BlendState(), "unused-zero-allocation");
		const auto original = Read(gpu, source.texture.get(), 4);
		auto* targetView = target.view.get();
		gpu.context->OMSetRenderTargets(1, &targetView, source.source.get());
		gpu.context->OMSetDepthStencilState(renderer.legacyDepth.get(), 0x43);
		const float blendFactors[] = { .1f, .2f, .3f, .4f };
		gpu.context->OMSetBlendState(renderer.legacyBlend.get(), blendFactors, 0xa5a5a5a5);
		auto* shaderView = source.shader.get();
		gpu.context->PSSetShaderResources(7, 1, &shaderView);
		const D3D11_VIEWPORT viewport{ .5f, .5f, 11, 12, 0, 1 };
		gpu.context->RSSetViewports(1, &viewport);
		const Bindings before(gpu);
		Check(Begin(owner, gpu, source, target), "scene-begin");
		Check(before == Bindings(gpu), "begin-preserves-om-srv-viewport-bindings");
		ExpectDepth(gpu, owner.View(true), Formats[0], .625f, 0x59, "scene-copy-including-stencil");
		const auto after = Read(gpu, source.texture.get(), 4);
		Check(original == after, "source-depth-stencil-bytes-unchanged-after-copy");
		measurements << Csv(currentCase) << ",source-before-after,FNV1a64," << Hash(original) << ',' << Hash(after) << ",0\n";
		D3D11_DEPTH_STENCIL_VIEW_DESC sourceDescription{}, writable{}, readOnly{};
		source.source->GetDesc(&sourceDescription);
		owner.View(true)->GetDesc(&writable);
		owner.ReadOnlyView(true)->GetDesc(&readOnly);
		Check(sourceDescription.Flags == (D3D11_DSV_READ_ONLY_DEPTH | D3D11_DSV_READ_ONLY_STENCIL), "source-readonly-flags-preserved");
		Check(writable.Flags == 0 && readOnly.Flags == sourceDescription.Flags, "private-writable-and-protected-views");
		Check(!owner.View(false), "scene-cache-does-not-allocate-off-cache");
		auto* firstIdentity = owner.View(true);
		gpu.context->ClearState();
		source.Clear(gpu, .375f, 0x27);
		Check(Begin(owner, gpu, source, target), "next-frame-begin");
		Check(owner.View(true) == firstIdentity, "same-description-resource-identity-reused");
		ExpectDepth(gpu, owner.View(true), Formats[0], .375f, 0x27, "scene-copy-refresh");
		source.Clear(gpu, .625f);
		Check(Begin(owner, gpu, source, target), "self-occlusion-frame-begin");
		const auto hiddenByScene = renderer.Draw(gpu, target, owner.View(true), owner.WriteState(), owner.BlendState(), .8f, .8f, false, false, true);
		Check(hiddenByScene[0] == 0 && hiddenByScene[1] == 0 && hiddenByScene[2] == 255, "scene-inclusive-mode-rejects-opaque-behind-original-scene");
		Red(renderer.Draw(gpu, target, owner.View(true), owner.WriteState(), owner.BlendState(), .2f, .4f), "mesh-self-occlusion-less");
		ExpectDepth(gpu, owner.View(true), Formats[0], .2f, 0x59, "nearest-depth-written-less");
		Check(Begin(owner, gpu, source, target), "reverse-order-frame-begin");
		Red(renderer.Draw(gpu, target, owner.View(true), owner.WriteState(), owner.BlendState(), .4f, .2f, false, true), "nearest-surface-order-independent-less");
		Check(Begin(owner, gpu, source, target), "instance-frame-begin");
		Red(renderer.Draw(gpu, target, owner.View(true), owner.WriteState(), owner.BlendState(), .2f, .4f, true), "different-instances-nearest-less");
		ExpectDepth(gpu, source.source.get(), Formats[0], .625f, 0x59, "opaque-draw-never-writes-original-depth");
		D3D11_DEPTH_STENCIL_DESC writeState{};
		D3D11_BLEND_DESC blendState{};
		owner.WriteState()->GetDesc(&writeState);
		owner.BlendState()->GetDesc(&blendState);
		Check(writeState.DepthEnable && writeState.DepthWriteMask == D3D11_DEPTH_WRITE_MASK_ALL && !writeState.StencilEnable && writeState.DepthFunc == D3D11_COMPARISON_LESS_EQUAL, "write-state-contract");
		Check(!blendState.RenderTarget[0].BlendEnable && blendState.RenderTarget[0].RenderTargetWriteMask == D3D11_COLOR_WRITE_ENABLE_ALL, "opaque-blend-disabled-contract");
		Case("readonly-publication-and-external-zero-write-state");
		auto* published = owner.ReadOnlyView(true);
		Check(published && Texture(published) == Texture(owner.View(true)), "readonly-publication-references-single-pass-depth");
		const auto privateBefore = Read(gpu, Texture(published).get(), 4);
		D3D11_DEPTH_STENCIL_DESC zeroWrite{};
		renderer.legacyDepth->GetDesc(&zeroWrite);
		Check(zeroWrite.DepthEnable && zeroWrite.DepthWriteMask == D3D11_DEPTH_WRITE_MASK_ZERO && zeroWrite.DepthFunc == writeState.DepthFunc, "external-zero-write-state-contract");
		// A later independent mode may fail. Successfully colored On depth remains ready.
		Check(!Begin(owner, gpu, source, target, false, D3D11_COMPARISON_LESS_EQUAL, owner.ResidentBytes()), "later-off-allocation-fails-without-extra-budget");
		Check(owner.ReadOnlyView(true) == published && !owner.View(false), "later-off-failure-keeps-ready-on-publication");
		const auto behind = renderer.Draw(gpu, target, published, renderer.legacyDepth.get(), renderer.legacyBlend.get(), .3f, .3f, false, false, true);
		Check(behind[0] == 0 && behind[1] == 0 && behind[2] == 255, "private-readonly-view-occludes-transparent-behind-opaque");
		const auto front = renderer.Draw(gpu, target, published, renderer.legacyDepth.get(), renderer.legacyBlend.get(), .1f, .1f, false, false, true);
		Check(std::abs(int(front[0]) - 128) <= 1 && front[1] == 0 && std::abs(int(front[2]) - 128) <= 1, "private-readonly-view-preserves-zero-write-alpha-front");
		const auto privateAfter = Read(gpu, Texture(published).get(), 4);
		Check(privateBefore == privateAfter, "external-zero-write-draw-preserves-private-depth-stencil-bytes");
		measurements << Csv(currentCase) << ",private-before-after,FNV1a64," << Hash(privateBefore) << ',' << Hash(privateAfter) << ",0\n";
		ExpectDepth(gpu, owner.View(true), Formats[0], .2f, 0x59, "transparent-does-not-change-private-depth");
		const auto sourceAfterDraw = Read(gpu, source.texture.get(), 4);
		Check(original == sourceAfterDraw, "single-pass-and-readonly-draws-preserve-original-depth-stencil-bytes");
		measurements << Csv(currentCase) << ",source-before-after-draw,FNV1a64," << Hash(original) << ',' << Hash(sourceAfterDraw) << ",0\n";

		Case("off-mode-independent-and-reversed-depth");
		source.Clear(gpu, .1f);
		Check(Begin(owner, gpu, source, target, false), "off-begin-less");
		Check(owner.View(false) != owner.View(true), "off-has-independent-cache");
		ExpectDepth(gpu, owner.View(false), Formats[0], 1, 0, "off-clear-less");
		Red(renderer.Draw(gpu, target, owner.View(false), owner.WriteState(), owner.BlendState(), .2f, .4f, true), "off-ignores-scene-but-self-occludes-less");
		Check(Begin(owner, gpu, source, target, false), "off-next-frame-begin");
		ExpectDepth(gpu, owner.View(false), Formats[0], 1, 0, "off-next-frame-cleared-no-residue");
		ExpectDepth(gpu, owner.View(true), Formats[0], .2f, 0x59, "off-does-not-change-scene-cache");
		source.Clear(gpu, .9f);
		Check(Begin(owner, gpu, source, target, false, D3D11_COMPARISON_GREATER_EQUAL), "off-begin-greater");
		ExpectDepth(gpu, owner.View(false), Formats[0], 0, 0, "off-clear-greater");
		Red(renderer.Draw(gpu, target, owner.View(false), owner.WriteState(), owner.BlendState(), .8f, .6f), "off-ignores-scene-but-self-occludes-greater");
		source.Clear(gpu, .375f);
		Check(Begin(owner, gpu, source, target, true, D3D11_COMPARISON_GREATER_EQUAL), "scene-begin-greater");
		Red(renderer.Draw(gpu, target, owner.View(true), owner.WriteState(), owner.BlendState(), .8f, .6f, true), "different-instances-nearest-greater");
		ExpectDepth(gpu, owner.View(true), Formats[0], .8f, 0x59, "nearest-depth-written-greater");
		Check(Begin(owner, gpu, source, target, true, D3D11_COMPARISON_GREATER_EQUAL), "reverse-greater-frame-begin");
		Red(renderer.Draw(gpu, target, owner.View(true), owner.WriteState(), owner.BlendState(), .6f, .8f, false, true), "nearest-surface-order-independent-greater");
		ExpectDepth(gpu, source.source.get(), Formats[0], .375f, 0x59, "greater-draw-preserves-original-depth");
		gpu.context->ClearState();
	}
	void TestFormats(Device& gpu, Renderer& renderer)
	{
		for (const auto& format : Formats) {
			for (bool typed : { false, true }) {
				Case(std::string("format-") + format.name + (typed ? "-typed" : "-typeless"));
				Depth source(gpu, 8, format, 1, 1, 0, 1, true, typed);
				Target target(gpu, 8);
				DepthResources owner;
				source.Clear(gpu, .45f);
				Check(Begin(owner, gpu, source, target), "supported-format-copy-begin");
				const bool stencil = format.depth == DXGI_FORMAT_D24_UNORM_S8_UINT || format.depth == DXGI_FORMAT_D32_FLOAT_S8X24_UINT;
				ExpectDepth(gpu, owner.View(true), format, .45f, stencil ? 0x59 : 0, "supported-format-copy-values");
				const auto privateBefore = Read(gpu, Texture(owner.View(true)).get(), format.pixelBytes);
				const auto behind = renderer.Draw(gpu, target, owner.ReadOnlyView(true), renderer.legacyDepth.get(), renderer.legacyBlend.get(), .75f, .75f, false, false, true);
				Check(behind[0] == 0 && behind[1] == 0 && behind[2] == 255, "supported-format-readonly-dsv-rejects-behind");
				const auto front = renderer.Draw(gpu, target, owner.ReadOnlyView(true), renderer.legacyDepth.get(), renderer.legacyBlend.get(), .25f, .25f, false, false, true);
				Check(std::abs(int(front[0]) - 128) <= 1 && front[1] == 0 && std::abs(int(front[2]) - 128) <= 1, "supported-format-external-zero-write-alpha-front");
				Check(privateBefore == Read(gpu, Texture(owner.View(true)).get(), format.pixelBytes), "supported-format-readonly-draws-preserve-private-bytes");
				Check(Begin(owner, gpu, source, target, false), "supported-format-clear-begin");
				ExpectDepth(gpu, owner.View(false), format, 1, 0, "supported-format-clear-values");
				Check(owner.ResidentBytes() == 2 * (8 * 8 * format.pixelBytes + 4 * ObjectCharge) + 2 * ObjectCharge, "supported-format-owned-charge");
				D3D11_DEPTH_STENCIL_VIEW_DESC readOnly{};
				owner.ReadOnlyView(true)->GetDesc(&readOnly);
				const UINT expectedFlags = D3D11_DSV_READ_ONLY_DEPTH | (stencil ? D3D11_DSV_READ_ONLY_STENCIL : 0);
				Check(readOnly.Format == format.depth && readOnly.ViewDimension == D3D11_DSV_DIMENSION_TEXTURE2D && readOnly.Texture2D.MipSlice == 0 &&
					readOnly.Flags == expectedFlags, "readonly-published-view-format-and-flags-contract");
				auto privateTexture = Texture(owner.View(true));
				D3D11_TEXTURE2D_DESC privateDescription{};
				privateTexture->GetDesc(&privateDescription);
				Check(privateDescription.Format == format.texture && privateDescription.BindFlags == D3D11_BIND_DEPTH_STENCIL, "private-texture-compatible-family-and-dsv-only-binding");
				auto* identity = owner.View(true);
				Check(Begin(owner, gpu, source, target), "typed-or-typeless-second-frame-begin");
				Check(owner.View(true) == identity, "typed-or-typeless-cache-reuses-identity");
			}
		}
	}
	void TestBudgets(Device& gpu, Device& other)
	{
		Case("budget-active-candidate-retired-and-poll");
		Depth smallDepth(gpu, 16), medium(gpu, 32), large(gpu, 64);
		Target smallTarget(gpu, 16), mediumTarget(gpu, 32), largeTarget(gpu, 64);
		smallDepth.Clear(gpu, .5f); medium.Clear(gpu, .6f); large.Clear(gpu, .7f);
		DepthResources owner;
		const uint64_t smallCache = 16 * 16 * 4 + 4 * ObjectCharge;
		const uint64_t mediumCache = 32 * 32 * 4 + 4 * ObjectCharge;
		const uint64_t largeCache = 64 * 64 * 4 + 4 * ObjectCharge;
		const uint64_t states = 2 * ObjectCharge;
		const size_t namesBefore = NamingFixture::calls.size();
		Check(!Begin(owner, gpu, smallDepth, smallTarget, true, D3D11_COMPARISON_LESS_EQUAL, smallCache + states - 1), "initial-one-byte-under-budget-rejected");
		Check(owner.ResidentBytes() == 0 && NamingFixture::calls.size() == namesBefore, "budget-reject-before-any-device-allocation");
		Check(Begin(owner, gpu, smallDepth, smallTarget, true, D3D11_COMPARISON_LESS_EQUAL, smallCache + states), "initial-exact-budget-admitted");
		auto* smallIdentity = owner.View(true);
		Check(owner.ResidentBytes() == smallCache + states, "initial-charge-exact");
		Check(!Begin(owner, gpu, medium, mediumTarget, true, D3D11_COMPARISON_LESS_EQUAL, smallCache + states + mediumCache - 1), "resize-old-plus-new-peak-rejected");
		Check(!owner.View(true) && !owner.ReadOnlyView(true) && !owner.WriteState() && !owner.BlendState(), "failed-resize-unpublishes-old-frame-views-and-states");
		Check(owner.ResidentBytes() == smallCache + states, "failed-resize-does-not-hide-old-resident");
		Check(Begin(owner, gpu, smallDepth, smallTarget, true, D3D11_COMPARISON_LESS_EQUAL, smallCache + states), "same-description-recover-after-failed-resize");
		Check(owner.View(true) == smallIdentity, "failed-resize-keeps-reusable-allocation");
		Check(!Begin(owner, gpu, smallDepth, smallTarget, false, D3D11_COMPARISON_LESS_EQUAL, 2 * smallCache + states - 1), "second-cache-budget-includes-first-cache");
		Check(!owner.View(false) && owner.ResidentBytes() == smallCache + states, "failed-off-cache-not-published-or-charged");
		Check(Begin(owner, gpu, smallDepth, smallTarget, false, D3D11_COMPARISON_LESS_EQUAL, 2 * smallCache + states), "second-cache-exact-budget");
		const uint64_t firstPeak = 2 * smallCache + states + mediumCache;
		Check(Begin(owner, gpu, medium, mediumTarget, true, D3D11_COMPARISON_LESS_EQUAL, firstPeak), "resize-exact-overlap-budget");
		Check(owner.View(true) != smallIdentity && owner.ResidentBytes() == firstPeak, "replaced-cache-retained-and-counted-before-poll");
		owner.Poll(other.context.get());
		Check(owner.ResidentBytes() == firstPeak, "wrong-context-poll-does-not-release-retired");
		Check(!Begin(owner, gpu, large, largeTarget, true, D3D11_COMPARISON_LESS_EQUAL, firstPeak + largeCache - smallCache), "next-resize-cannot-forget-retired-charge");
		Check(owner.ResidentBytes() == firstPeak && !owner.View(true), "retired-budget-reject-fail-closed");
		// Only the TEST waits: reading a later GPU command makes the retirement EVENT complete.
		Read(gpu, medium.texture.get(), 4);
		owner.Poll(gpu.context.get());
		const uint64_t afterPoll = smallCache + mediumCache + states;
		Check(owner.ResidentBytes() == afterPoll, "completed-event-poll-reclaims-only-retired-cache");
		Check(Begin(owner, gpu, large, largeTarget, true, D3D11_COMPARISON_LESS_EQUAL, afterPoll + largeCache), "resize-after-poll-admitted");
		Check(owner.ResidentBytes() == afterPoll + largeCache, "second-retirement-still-counted");
		ExpectDepth(gpu, owner.View(true), Formats[0], .7f, 0x59, "resized-copy-values");
		owner.Poll(gpu.context.get());
		Check(owner.ResidentBytes() == smallCache + largeCache + states, "second-event-reclaimed-after-test-readback");
		Depth floatDepth(gpu, 64, Formats[2]);
		floatDepth.Clear(gpu, .25f);
		auto* packedIdentity = owner.View(true);
		Check(Begin(owner, gpu, floatDepth, largeTarget), "source-format-change-rebuild");
		Check(owner.View(true) != packedIdentity && owner.ResidentBytes() == smallCache + 2 * largeCache + states, "format-change-retains-old-plus-new");
		ExpectDepth(gpu, owner.View(true), Formats[2], .25f, 0, "format-change-copy-values");
		owner.Poll(gpu.context.get());
		Check(owner.ResidentBytes() == smallCache + largeCache + states, "format-change-retirement-completes");
		Check(!Begin(owner, gpu, floatDepth, largeTarget, true, D3D11_COMPARISON_LESS_EQUAL, owner.ResidentBytes() - 1), "lowered-budget-rejects-even-reuse");
		Check(!owner.View(true), "lowered-budget-cannot-publish-old-frame");
		Check(Begin(owner, gpu, floatDepth, largeTarget), "lowered-budget-recovery");
		const uint64_t beforeGreater = owner.ResidentBytes();
		Check(!Begin(owner, gpu, floatDepth, largeTarget, true, D3D11_COMPARISON_GREATER_EQUAL, beforeGreater + ObjectCharge - 1), "new-comparison-state-is-budgeted");
		Check(Begin(owner, gpu, floatDepth, largeTarget, true, D3D11_COMPARISON_GREATER_EQUAL, beforeGreater + ObjectCharge), "new-comparison-state-exact-budget");
		Check(owner.ResidentBytes() == beforeGreater + ObjectCharge, "comparison-state-charge-persisted");
	}
	void TestRejects(Device& gpu, Device& other)
	{
		Case("unsupported-layout-and-device-fail-closed");
		Depth source(gpu, 16);
		Target target(gpu, 16), smallerTarget(gpu, 8);
		source.Clear(gpu, .5f);
		DepthResources owner;
		Check(Begin(owner, gpu, source, target), "reject-fixture-initial-begin");
		const uint64_t resident = owner.ResidentBytes();
		auto reject = [&](Depth& depth, Target& color, const char* name) {
			const size_t before = NamingFixture::calls.size();
			Check(!Begin(owner, gpu, depth, color), name);
			Check(!owner.View(true) && !owner.ReadOnlyView(true) && !owner.WriteState() && !owner.BlendState(), std::string(name) + "-unpublished");
			Check(owner.ResidentBytes() == resident && before == NamingFixture::calls.size(), std::string(name) + "-no-new-device-allocation");
		};
		reject(source, smallerTarget, "source-target-size-mismatch");
		Depth depthMipsBase(gpu, 16, Formats[0], 2), depthMipOne(gpu, 32, Formats[0], 2, 1, 1);
		Target targetMipsBase(gpu, 16, 2), targetMipOne(gpu, 32, 2, 1, 1);
		reject(depthMipsBase, target, "source-extra-mips-rejected");
		reject(depthMipOne, target, "source-selected-nonzero-mip-rejected");
		reject(source, targetMipsBase, "target-extra-mips-rejected");
		reject(source, targetMipOne, "target-selected-nonzero-mip-rejected");
		Depth arrayDepth(gpu, 16, Formats[0], 1, 2);
		Target arrayTarget(gpu, 16, 1, 2);
		reject(arrayDepth, target, "source-array-view-rejected");
		reject(source, arrayTarget, "target-array-view-rejected");
		UINT depthQuality = 0, colorQuality = 0;
		Hr(gpu.device->CheckMultisampleQualityLevels(Formats[0].depth, 4, &depthQuality), "WARP depth MSAA support");
		Hr(gpu.device->CheckMultisampleQualityLevels(DXGI_FORMAT_R8G8B8A8_UNORM, 4, &colorQuality), "WARP color MSAA support");
		Check(depthQuality && colorQuality, "WARP-MSAA-negative-fixtures-supported");
		Depth multiDepth(gpu, 16, Formats[0], 1, 1, 0, 4);
		Target multiTarget(gpu, 16, 1, 1, 0, 4);
		reject(multiDepth, target, "source-target-sample-mismatch-rejected");
		reject(multiDepth, multiTarget, "matching-MSAA-explicitly-unsupported");
		reject(source, multiTarget, "target-MSAA-rejected");
		Check(!Begin(owner, gpu, source, target, true, D3D11_COMPARISON_ALWAYS), "unsupported-comparison-rejected");
		Check(!owner.View(true), "unsupported-comparison-no-stale-view");
		std::string error;
		Check(!owner.Begin(gpu.device.get(), gpu.context.get(), nullptr, target.view.get(), true, D3D11_COMPARISON_LESS_EQUAL, LargeBudget, error), "null-source-rejected");
		Check(!owner.Begin(gpu.device.get(), gpu.context.get(), source.source.get(), nullptr, true, D3D11_COMPARISON_LESS_EQUAL, LargeBudget, error), "null-target-rejected");
		Check(!owner.Begin(nullptr, gpu.context.get(), source.source.get(), target.view.get(), true, D3D11_COMPARISON_LESS_EQUAL, LargeBudget, error), "null-device-rejected");
		Check(!owner.Begin(gpu.device.get(), nullptr, source.source.get(), target.view.get(), true, D3D11_COMPARISON_LESS_EQUAL, LargeBudget, error), "null-context-rejected");
		com_ptr<ID3D11DeviceContext> deferred;
		Hr(gpu.device->CreateDeferredContext(0, deferred.put()), "fixture deferred context");
		Check(!owner.Begin(gpu.device.get(), deferred.get(), source.source.get(), target.view.get(), true, D3D11_COMPARISON_LESS_EQUAL, LargeBudget, error), "deferred-context-rejected");
		Check(Begin(owner, gpu, source, target), "valid-begin-recovers-after-layout-rejections");
		ExpectDepth(gpu, owner.View(true), Formats[0], .5f, 0x59, "source-unchanged-after-all-rejections");
		Depth foreign(other, 16);
		Target foreignTarget(other, 16);
		foreign.Clear(other, .75f);
		Check(!owner.Begin(gpu.device.get(), gpu.context.get(), foreign.source.get(), target.view.get(), true, D3D11_COMPARISON_LESS_EQUAL, LargeBudget, error), "foreign-source-device-rejected");
		Check(!owner.View(true) && !owner.View(false), "foreign-device-invalidates-both-modes");
		Check(!Begin(owner, other, foreign, foreignTarget), "owner-device-change-fails-closed");
		Check(owner.ResidentBytes() == resident, "device-change-keeps-old-resource-charge");
		Check(!owner.Begin(other.device.get(), gpu.context.get(), foreign.source.get(), foreignTarget.view.get(), true, D3D11_COMPARISON_LESS_EQUAL, LargeBudget, error), "mixed-context-device-rejected");
		DepthResources newOwner;
		Check(Begin(newOwner, other, foreign, foreignTarget), "new-owner-can-use-new-device");
		ExpectDepth(other, newOwner.View(true), Formats[0], .75f, 0x59, "new-device-copy-values");
		Check(Begin(owner, gpu, source, target), "original-device-owner-still-reusable");
	}
	size_t DebugMessages(Device& gpu, std::ofstream& output, const char* label)
	{
		size_t bad = 0;
		for (UINT64 index = 0; index < gpu.messages->GetNumStoredMessages(); ++index) {
			SIZE_T size = 0;
			Hr(gpu.messages->GetMessage(index, nullptr, &size), "debug message size");
			std::vector<uint8_t> storage(size);
			auto* message = reinterpret_cast<D3D11_MESSAGE*>(storage.data());
			Hr(gpu.messages->GetMessage(index, message, &size), "debug message");
			output << Csv(label) << ',' << int(message->Severity) << ',' << int(message->ID) << ',' << Csv(message->pDescription) << '\n';
			if (message->Severity <= D3D11_MESSAGE_SEVERITY_WARNING) ++bad;
		}
		return bad;
	}
}

int main(int count, char** arguments)
{
	if (count != 2) { std::cerr << "usage: mesh_opaque_depth_probe evidence-directory\n"; return 3; }
	const std::filesystem::path output = arguments[1];
	assertions.open(output / "assertions.csv");
	measurements.open(output / "measurements.csv");
	assertions << "case,assertion,pass\n";
	measurements << "case,measurement,kind,expected_or_before,actual_or_after,hash_or_auxiliary\n";
	try {
		if (!assertions || !measurements) throw std::runtime_error("evidence output unavailable");
		Device gpu, other;
		Renderer renderer(gpu);
		TestCopyAndDraw(gpu, renderer);
		TestFormats(gpu, renderer);
		TestBudgets(gpu, other);
		TestRejects(gpu, other);
		Case("canonical-naming-boundary-and-debug-cleanliness");
		std::ofstream names(output / "naming-calls.csv");
		names << "name\n";
		size_t ownedNames = 0;
		for (const auto& name : NamingFixture::calls) { names << Csv(name) << '\n'; if (name.starts_with("GPUParticles::MeshOpaqueDepth")) ++ownedNames; }
		Check(ownedNames > 20, "production-resources-states-and-queries-use-canonical-naming-entry");
		gpu.context->ClearState();
		other.context->ClearState();
		std::ofstream debug(output / "debug-messages.csv");
		debug << "device,severity,id,description\n";
		const size_t debugFailures = DebugMessages(gpu, debug, "primary") + DebugMessages(other, debug, "secondary");
		Check(debugFailures == 0, "all-positive-and-contract-negative-inputs-have-zero-debug-warnings-errors");
		std::ofstream summary(output / "summary.json");
		summary << "{\n  \"pass\":true,\n  \"cases\":" << cases << ",\n  \"assertions\":" << checks << ",\n  \"debugWarningsErrors\":" << debugFailures
			<< ",\n  \"warpDebug\":true,\n  \"productionReadbacks\":0,\n  \"namingBoundary\":\"test fixture calls SDK SetPrivateData with SDK GUID; canonical engine function not executed\"\n}\n";
		std::cout << "MESH_OPAQUE_DEPTH=PASS CASES=" << cases << " ASSERTIONS=" << checks << " DEBUG_WARNINGS_ERRORS=" << debugFailures << '\n';
		return 0;
	} catch (const AssertionFailure& failure) {
		std::cerr << "ASSERTION_FAILED=" << failure.what() << " CASE=" << currentCase << " ASSERTIONS=" << checks << '\n';
		return 2;
	} catch (const std::exception& failure) {
		std::cerr << "INFRASTRUCTURE_FAILED=" << failure.what() << " CASE=" << currentCase << '\n';
		return 3;
	}
}
