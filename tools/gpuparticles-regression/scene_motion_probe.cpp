#include "GPUParticlesSceneMotion.h"

#include <d3d11sdklayers.h>
#include <DirectXPackedVector.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <iterator>
#include <limits>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace
{
	using winrt::com_ptr;
	using Float4 = std::array<float, 4>;
	using Matrix = std::array<Float4, 4>;
	using Frame = std::array<Float4, 45>;
	constexpr UINT extent = 4;
	constexpr Float4 backgroundColor{ 0.3125f, 0.1875f, 0.5f, 0.6875f };
	constexpr Float4 backgroundMotion{ 0.21875f, -0.34375f, 0.6875f, 0.4375f };
	constexpr Float4 eye{ 16, -8, 4, 0 };
	constexpr Float4 translatedPreviousEye{ 15.5f, -7.25f, 4.5f, 0 };
	constexpr Matrix projection{ Float4{ 2, 0.5f, 0, 0.25f }, Float4{ -0.25f, 1, 0, -0.125f },
		Float4{ 0, 0, 1, -0.25f }, Float4{ 0, 0, 1, 0 } };
	constexpr Matrix rotatedProjection{ Float4{ 1.5f, -0.25f, 0, -0.125f }, Float4{ 0.5f, 1.25f, 0, 0.25f },
		Float4{ 0, 0, 1, -0.25f }, Float4{ 0.5f, 0, 1, 0 } };

	struct ProbeInput
	{
		Float4 color{ 0.171875f, 0.265625f, 0.34375f, 0.375f };
		Float4 positionAndEnabled{ 17, -8.5f, 8, 1 };
		Float4 velocityAndStep{ 1, 0.5f, 1, 0.5f };
		Float4 currentEye = eye;
	};
	static_assert(sizeof(ProbeInput) == 4 * 16 && sizeof(Frame) == 45 * 16);

	struct Case
	{
		const char* name;
		bool writesMotion;
		std::array<double, 2> rawMotion{};
		ProbeInput input{};
		Float4 previousEye = eye;
		Matrix previousProjection = projection;
	};

	auto Cases()
	{
		// Independent oracle: project the fixed camera-space points to UV = (.5+x/(2*w), .5-y/(2*w)).
		// Current UV is (3/4, 39/64). The previous UVs below are hand-derived from the inputs;
		// no shared HLSL, cross-matrix dot products, or second motion implementation in the oracle.
		constexpr std::array velocity{ 5.0 / 8 - 3.0 / 4, 9.0 / 14 - 39.0 / 64 };
		constexpr std::array translation{ 7.0 / 8 - 3.0 / 4, 3.0 / 4 - 39.0 / 64 };
		constexpr std::array rotation{ 2.0 / 3 - 3.0 / 4, 35.0 / 72 - 39.0 / 64 };
		constexpr std::array combined{ 41.0 / 56 - 3.0 / 4, 4.0 / 7 - 39.0 / 64 };
		Case cameraTranslation{ "camera-translation-only", true, translation };
		cameraTranslation.input.velocityAndStep = {};
		cameraTranslation.previousEye = translatedPreviousEye;
		Case cameraRotation{ "camera-matrix-only", true, rotation };
		cameraRotation.input.velocityAndStep = {};
		cameraRotation.previousProjection = rotatedProjection;
		Case cameraAndVelocity{ "camera-plus-velocity", true, combined };
		cameraAndVelocity.input.velocityAndStep[1] = -0.5f;
		cameraAndVelocity.previousEye = translatedPreviousEye;
		cameraAndVelocity.previousProjection = rotatedProjection;
		Case staticParticle{ "static-with-coverage", true };
		staticParticle.input.velocityAndStep = {};
		Case fullCoverage{ "full-coverage", true, velocity };
		fullCoverage.input.color[3] = 1;
		Case invalidStep = cameraTranslation;
		invalidStep.name = "negative-step-retains-camera-motion";
		invalidStep.input.velocityAndStep = { 1, 0.5f, 1, -0.5f };
		Case uncovered{ "zero-coverage", false };
		uncovered.input.color[3] = 0;
		Case disabled{ "motion-disabled", false };
		disabled.input.positionAndEnabled[3] = 0;
		Case behind{ "previous-behind-camera", false };
		behind.input.velocityAndStep = {};
		behind.previousEye[2] = 12;
		Case zeroW = behind;
		zeroW.name = "previous-zero-clip-w";
		zeroW.previousEye[2] = 8;
		Case tinyW{ "previous-positive-w-below-cutoff", false };
		tinyW.input.velocityAndStep = {};
		// A finite, in-range UV after division; only rejecting the small w protects the background.
		constexpr float w = 0x1p-18f;
		tinyW.previousProjection = { Float4{ 0, 0, 0, w / 4 }, Float4{ 0, 0, 0, -w / 8 }, projection[2], Float4{ 0, 0, 0, w } };
		Case nonfinitePosition{ "previous-nonfinite-position", false };
		nonfinitePosition.previousEye[0] = std::numeric_limits<float>::quiet_NaN();
		Case outside{ "previous-more-than-a-viewport", false };
		outside.previousEye[0] = 8;
		Case overflowW{ "previous-clip-w-overflow", false };
		// Finite input registers, but the previous homogeneous w overflows to +inf.
		overflowW.previousProjection[3][2] = (std::numeric_limits<float>::max)();
		return std::array{ Case{ "velocity-only", true, velocity }, cameraTranslation, cameraRotation,
			cameraAndVelocity, staticParticle, fullCoverage, invalidStep, uncovered, disabled, behind,
			zeroW, tinyW, nonfinitePosition, outside, overflowW };
	}

	Frame MakeFrame(const Case& test)
	{
		Frame frame{};
		// Original FrameBuffer::PerFrame b12 packing; poison the jittered VP and c40 (unexpected inputs).
		frame[8] = { 103, 107, 109, 113 };
		frame[11] = { 1, 2, 3, 4 };
		std::copy(projection.begin(), projection.end(), frame.begin() + 12);
		std::copy(test.previousProjection.begin(), test.previousProjection.end(), frame.begin() + 16);
		frame[40] = { -101, 53, 23, 0 };
		frame[41] = test.previousEye;
		frame[41][3] = 0.75f; // not a position channel (dynamic-resolution clamp offset in native b12)
		return frame;
	}

	void CheckResult(HRESULT code, const char* operation)
	{
		if (FAILED(code)) {
			std::ostringstream message;
			message << operation << ": HRESULT=0x" << std::hex << static_cast<unsigned>(code);
			throw std::runtime_error(message.str());
		}
	}

	struct StateChecks
	{
		unsigned count = 0;
		unsigned failed = 0;
		void Check(bool result, std::string_view label)
		{
			++count;
			failed += !result;
			std::cout << "STATE " << (result ? "PASS " : "FAIL ") << label << '\n';
		}
	};

	struct Format
	{
		DXGI_FORMAT dxgi;
		const char* name;
		unsigned channels;
		bool half;
	};
	constexpr Format rgba32{ DXGI_FORMAT_R32G32B32A32_FLOAT, "R32G32B32A32_FLOAT", 4, false };
	constexpr Format rg16{ DXGI_FORMAT_R16G16_FLOAT, "R16G16_FLOAT", 2, true };
	constexpr std::array formats{ rg16, Format{ DXGI_FORMAT_R32G32_FLOAT, "R32G32_FLOAT", 2, false },
		Format{ DXGI_FORMAT_R16G16B16A16_FLOAT, "R16G16B16A16_FLOAT", 4, true }, rgba32 };

	struct Target
	{
		com_ptr<ID3D11Texture2D> texture;
		com_ptr<ID3D11RenderTargetView> view;
	};

	D3D11_TEXTURE2D_DESC TextureDesc(DXGI_FORMAT format)
	{
		return { extent, extent, 1, 1, format, { 1, 0 }, D3D11_USAGE_DEFAULT, D3D11_BIND_RENDER_TARGET, 0, 0 };
	}

	Target MakeTarget(ID3D11Device* device, const D3D11_TEXTURE2D_DESC& description, const D3D11_RENDER_TARGET_VIEW_DESC* view = nullptr)
	{
		Target target;
		CheckResult(device->CreateTexture2D(&description, nullptr, target.texture.put()), "Create RTV texture");
		CheckResult(device->CreateRenderTargetView(target.texture.get(), view, target.view.put()), "Create RTV");
		return target;
	}

	bool Compatible(ID3D11Device* device, const Target& color, const Target& motion)
	{
		return GPUParticlesSceneMotion::CompatibleTargets(device, color.view.get(), color.texture.get(), motion.view.get(), motion.texture.get());
	}

	void CheckTargetRejection(StateChecks& checks, ID3D11Device* device, const Target& color, const Target& motion)
	{
		checks.Check(!Compatible(device, color, {}), "missing motion texture/view rejected");
		checks.Check(!Compatible(device, color, color), "same texture rejected");
		const auto otherMotion = MakeTarget(device, TextureDesc(rg16.dxgi));
		checks.Check(!GPUParticlesSceneMotion::CompatibleTargets(device, color.view.get(), color.texture.get(),
			motion.view.get(), otherMotion.texture.get()), "mismatched texture/view rejected");
		auto desc = TextureDesc(rg16.dxgi);
		++desc.Width;
		checks.Check(!Compatible(device, color, MakeTarget(device, desc)), "wrong width rejected");
		desc = TextureDesc(DXGI_FORMAT_R8G8B8A8_UNORM);
		checks.Check(!Compatible(device, color, MakeTarget(device, desc)), "unsigned encoded motion rejected");
		desc = TextureDesc(rg16.dxgi);
		desc.MipLevels = 2;
		D3D11_RENDER_TARGET_VIEW_DESC mipView{};
		mipView.Format = desc.Format;
		mipView.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;
		mipView.Texture2D.MipSlice = 1;
		checks.Check(!Compatible(device, color, MakeTarget(device, desc, &mipView)), "nonzero mip rejected");
		desc = TextureDesc(rg16.dxgi);
		desc.ArraySize = 2;
		checks.Check(!Compatible(device, color, MakeTarget(device, desc)), "2D array view rejected");
		UINT quality = 0;
		CheckResult(device->CheckMultisampleQualityLevels(rg16.dxgi, 2, &quality), "Check 2x MSAA support");
		if (quality) {
			desc = TextureDesc(rg16.dxgi);
			desc.SampleDesc.Count = 2;
			checks.Check(!Compatible(device, color, MakeTarget(device, desc)), "2x MSAA view rejected");
		} else {
			std::cout << "STATE SKIP 2x MSAA unsupported on WARP\n";
		}
		com_ptr<ID3D11Device> otherDevice;
		CheckResult(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION,
			otherDevice.put(), nullptr, nullptr), "Create second WARP device");
		checks.Check(!Compatible(device, color, MakeTarget(otherDevice.get(), TextureDesc(rg16.dxgi))), "foreign-device motion rejected");
		checks.Check(!Compatible(device, MakeTarget(otherDevice.get(), TextureDesc(rgba32.dxgi)), motion), "foreign-device color rejected");
	}

	com_ptr<ID3D11BlendState> MakeBlend(ID3D11Device* device, const D3D11_BLEND_DESC& desc)
	{
		com_ptr<ID3D11BlendState> state;
		CheckResult(device->CreateBlendState(&desc, state.put()), "Create blend state");
		return state;
	}

	bool SameTargetBlend(const D3D11_RENDER_TARGET_BLEND_DESC& first, const D3D11_RENDER_TARGET_BLEND_DESC& second)
	{
		return first.BlendEnable == second.BlendEnable && first.SrcBlend == second.SrcBlend && first.DestBlend == second.DestBlend &&
			first.BlendOp == second.BlendOp && first.SrcBlendAlpha == second.SrcBlendAlpha && first.DestBlendAlpha == second.DestBlendAlpha &&
			first.BlendOpAlpha == second.BlendOpAlpha && first.RenderTargetWriteMask == second.RenderTargetWriteMask;
	}

	struct Blend
	{
		const char* name;
		bool additive;
		com_ptr<ID3D11BlendState> base, motion;
	};

	Blend MakeBlends(ID3D11Device* device, bool additive, StateChecks& checks)
	{
		// Scene particle bases: additive ONE/ONE; both alpha modes already premultiply and use ONE/INV_SRC_ALPHA.
		// In both cases RT0 alpha is preserved (ZERO/ONE), not repurposed for velocity coverage.
		D3D11_BLEND_DESC desc{};
		desc.RenderTarget[0] = { TRUE, D3D11_BLEND_ONE, additive ? D3D11_BLEND_ONE : D3D11_BLEND_INV_SRC_ALPHA,
			D3D11_BLEND_OP_ADD, D3D11_BLEND_ZERO, D3D11_BLEND_ONE, D3D11_BLEND_OP_ADD, D3D11_COLOR_WRITE_ENABLE_ALL };
		Blend blend{ additive ? "additive" : "premultiplied-over", additive, MakeBlend(device, desc),
			MakeBlend(device, GPUParticlesSceneMotion::WithMotionBlend(desc)) };
		D3D11_BLEND_DESC base{}, variant{};
		blend.base->GetDesc(&base);
		blend.motion->GetDesc(&variant);
		const auto& rt1 = variant.RenderTarget[1];
		checks.Check(!base.IndependentBlendEnable && variant.IndependentBlendEnable &&
			SameTargetBlend(base.RenderTarget[0], variant.RenderTarget[0]) && variant.AlphaToCoverageEnable == base.AlphaToCoverageEnable,
			std::string(blend.name) + " real D3D state keeps RT0 unchanged");
		checks.Check(rt1.BlendEnable && rt1.SrcBlend == D3D11_BLEND_SRC_ALPHA && rt1.DestBlend == D3D11_BLEND_INV_SRC_ALPHA &&
			rt1.BlendOp == D3D11_BLEND_OP_ADD && rt1.RenderTargetWriteMask == (D3D11_COLOR_WRITE_ENABLE_RED | D3D11_COLOR_WRITE_ENABLE_GREEN),
			std::string(blend.name) + " real D3D RT1 independent alpha-lerp/XY mask");
		return blend;
	}

	void CheckAliasScope(StateChecks& checks, ID3D11Device* device, ID3D11DeviceContext* context, const Target& color,
		ID3D11BlendState* blend)
	{
		// Independent state-only test: real typed views of a typeless texture, no engine hooks needed.
		auto desc = TextureDesc(DXGI_FORMAT_R16G16_TYPELESS);
		desc.BindFlags |= D3D11_BIND_SHADER_RESOURCE;
		D3D11_RENDER_TARGET_VIEW_DESC rtvDesc{};
		rtvDesc.Format = rg16.dxgi;
		rtvDesc.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;
		const auto motion = MakeTarget(device, desc, &rtvDesc);
		const auto unrelated = MakeTarget(device, desc, &rtvDesc);
		checks.Check(Compatible(device, color, motion), "typed RG16 RTV of typeless texture accepted");
		D3D11_SHADER_RESOURCE_VIEW_DESC srvDesc{};
		srvDesc.Format = rg16.dxgi;
		srvDesc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
		srvDesc.Texture2D.MipLevels = 1;
		com_ptr<ID3D11ShaderResourceView> alias, sentinel;
		CheckResult(device->CreateShaderResourceView(motion.texture.get(), &srvDesc, alias.put()), "Create motion SRV");
		CheckResult(device->CreateShaderResourceView(unrelated.texture.get(), &srvDesc, sentinel.put()), "Create unrelated SRV");
		struct Stage
		{
			const char* name;
			UINT slot;
			decltype(&ID3D11DeviceContext::VSSetShaderResources) set;
			decltype(&ID3D11DeviceContext::VSGetShaderResources) get;
		};
		const std::array stages{
			Stage{ "VS", 0, &ID3D11DeviceContext::VSSetShaderResources, &ID3D11DeviceContext::VSGetShaderResources },
			Stage{ "HS", 17, &ID3D11DeviceContext::HSSetShaderResources, &ID3D11DeviceContext::HSGetShaderResources },
			Stage{ "DS", 31, &ID3D11DeviceContext::DSSetShaderResources, &ID3D11DeviceContext::DSGetShaderResources },
			Stage{ "GS", 64, &ID3D11DeviceContext::GSSetShaderResources, &ID3D11DeviceContext::GSGetShaderResources },
			Stage{ "PS", 126, &ID3D11DeviceContext::PSSetShaderResources, &ID3D11DeviceContext::PSGetShaderResources },
			Stage{ "CS", 127, &ID3D11DeviceContext::CSSetShaderResources, &ID3D11DeviceContext::CSGetShaderResources }
		};
		auto* aliasView = alias.get();
		auto* sentinelView = sentinel.get();
		auto* colorView = color.view.get();
		context->OMSetRenderTargets(1, &colorView, nullptr);
		constexpr UINT mask = 0xA5A5A5A5u;
		constexpr Float4 factor{ 0.125f, 0.25f, 0.5f, 0.75f };
		context->OMSetBlendState(blend, factor.data(), mask);
		for (const auto& stage : stages) {
			(context->*stage.set)(stage.slot, 1, &aliasView);
			(context->*stage.set)((stage.slot + 1) % 128, 1, &sentinelView);
		}
		auto CheckViews = [&](ID3D11ShaderResourceView* expected, const char* action) {
			for (const auto& stage : stages) {
				com_ptr<ID3D11ShaderResourceView> readAlias, readSentinel;
				(context->*stage.get)(stage.slot, 1, readAlias.put());
				(context->*stage.get)((stage.slot + 1) % 128, 1, readSentinel.put());
				checks.Check(readAlias.get() == expected && readSentinel.get() == sentinelView, std::string(stage.name) + action);
			}
		};
		CheckViews(aliasView, " seeds alias and unrelated SRV");
		{
			GPUParticlesSceneMotion::ReadAliasScope aliases(context, motion.texture.get());
			CheckViews(nullptr, " clears only aliases before RTV binding");
			ID3D11RenderTargetView* targets[]{ colorView, motion.view.get() };
			context->OMSetRenderTargets(2, targets, nullptr);
			ID3D11RenderTargetView* bound[2]{};
			context->OMGetRenderTargets(2, bound, nullptr);
			checks.Check(bound[0] == targets[0] && bound[1] == targets[1], "dual OM targets active inside guard");
			for (auto* view : bound) {
				if (view) { view->Release(); }
			}
		}
		CheckViews(aliasView, " restores aliases and retains unrelated SRV");
		ID3D11RenderTargetView* bound[2]{};
		context->OMGetRenderTargets(2, bound, nullptr);
		checks.Check(!bound[0] && !bound[1], "guard releases OM outputs before restoring SRVs (caller owns OM restore)");
		for (auto* view : bound) {
			if (view) { view->Release(); }
		}
		com_ptr<ID3D11BlendState> observedBlend;
		Float4 observedFactor{};
		UINT observedMask = 0;
		context->OMGetBlendState(observedBlend.put(), observedFactor.data(), &observedMask);
		checks.Check(observedBlend.get() == blend && observedMask == mask && observedFactor == factor, "guard leaves blend factors/state/sample mask untouched");
		context->ClearState();
	}

	std::vector<char> LoadShader(const std::filesystem::path& path)
	{
		std::ifstream file(path, std::ios::binary);
		if (!file) { throw std::runtime_error("Could not open shader bytecode"); }
		std::vector<char> bytes(std::istreambuf_iterator<char>{ file }, {});
		if (bytes.empty()) { throw std::runtime_error("Empty shader bytecode"); }
		return bytes;
	}

	com_ptr<ID3D11Buffer> MakeConstantBuffer(ID3D11Device* device, UINT size)
	{
		D3D11_BUFFER_DESC description{ size, D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER, 0, 0, 0 };
		com_ptr<ID3D11Buffer> buffer;
		CheckResult(device->CreateBuffer(&description, nullptr, buffer.put()), "Create constant buffer");
		return buffer;
	}

	com_ptr<ID3D11Texture2D> MakeReadback(ID3D11Device* device, const Format& format)
	{
		auto desc = TextureDesc(format.dxgi);
		desc.Usage = D3D11_USAGE_STAGING;
		desc.BindFlags = 0;
		desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
		com_ptr<ID3D11Texture2D> texture;
		CheckResult(device->CreateTexture2D(&desc, nullptr, texture.put()), "Create staging texture");
		return texture;
	}

	Float4 ReadPixel(ID3D11DeviceContext* context, const Target& target, ID3D11Texture2D* readback, const Format& format)
	{
		context->CopyResource(readback, target.texture.get());
		D3D11_MAPPED_SUBRESOURCE mapped{};
		CheckResult(context->Map(readback, 0, D3D11_MAP_READ, 0, &mapped), "Map staging texture");
		Float4 value{};
		const auto size = format.half ? sizeof(std::uint16_t) : sizeof(float);
		const auto* pixel = static_cast<const char*>(mapped.pData) + 2 * mapped.RowPitch + 2 * size * format.channels;
		if (format.half) {
			for (unsigned component = 0; component < format.channels; ++component) {
				std::uint16_t bits;
				std::memcpy(&bits, pixel + component * size, size);
				value[component] = DirectX::PackedVector::XMConvertHalfToFloat(bits);
			}
		} else {
			std::memcpy(value.data(), pixel, size * format.channels);
		}
		context->Unmap(readback, 0);
		return value;
	}

	bool Near(float actual, double expected, double tolerance)
	{
		return std::isfinite(actual) && std::abs(actual - expected) <= tolerance;
	}

	unsigned CheckDebugMessages(ID3D11InfoQueue* queue, const std::filesystem::path& path)
	{
		std::ofstream log(path);
		log.exceptions(std::ios::badbit | std::ios::failbit);
		if (!queue) {
			log << "SDK debug layer unavailable; API state checks still ran.\n";
			return 0;
		}
		unsigned warnings = 0, errors = 0;
		const auto count = queue->GetNumStoredMessages();
		for (UINT64 index = 0; index < count; ++index) {
			SIZE_T size = 0;
			CheckResult(queue->GetMessage(index, nullptr, &size), "Count D3D message bytes");
			std::vector<char> data(size);
			auto* message = reinterpret_cast<D3D11_MESSAGE*>(data.data());
			CheckResult(queue->GetMessage(index, message, &size), "Read D3D message");
			log << "severity=" << message->Severity << " id=" << message->ID << ' ' << message->pDescription << '\n';
			warnings += message->Severity == D3D11_MESSAGE_SEVERITY_WARNING;
			errors += message->Severity <= D3D11_MESSAGE_SEVERITY_ERROR;
		}
		const auto discarded = queue->GetNumMessagesDiscardedByMessageCountLimit();
		log << "warnings=" << warnings << " errors=" << errors << " stored=" << count << " discarded=" << discarded << '\n';
		return warnings + errors + (discarded != 0);
	}
}

int wmain(int argc, wchar_t** argv) try
{
	if (argc > 3) { throw std::runtime_error("Usage: scene_motion_probe.exe [shader-directory [evidence-directory]]"); }
	const std::filesystem::path shaders = argc > 1 ? argv[1] : L".";
	const std::filesystem::path evidence = argc > 2 ? argv[2] : L".";
	com_ptr<ID3D11Device> device;
	com_ptr<ID3D11DeviceContext> context;
	D3D_FEATURE_LEVEL level{};
	const auto debugResult = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, D3D11_CREATE_DEVICE_DEBUG, nullptr, 0,
		D3D11_SDK_VERSION, device.put(), &level, context.put());
	com_ptr<ID3D11InfoQueue> queue;
	if (debugResult == DXGI_ERROR_SDK_COMPONENT_MISSING) {
		CheckResult(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION,
			device.put(), &level, context.put()), "Create WARP without optional SDK debug layer");
	} else {
		CheckResult(debugResult, "Create WARP debug device");
		CheckResult(device->QueryInterface(__uuidof(ID3D11InfoQueue), queue.put_void()), "Get WARP debug info queue");
	}
	std::cout << "DEVICE=WARP FEATURE_LEVEL=0x" << std::hex << level << std::dec << " DEBUG=" << (queue ? "yes" : "unavailable") << '\n';

	const auto vertexBytes = LoadShader(shaders / "fixture-vs.bin");
	const auto motionBytes = LoadShader(shaders / "fixture-motion-ps.bin");
	const auto colorBytes = LoadShader(shaders / "fixture-color-ps.bin");
	com_ptr<ID3D11VertexShader> vertex;
	com_ptr<ID3D11PixelShader> motionPixel, colorPixel;
	CheckResult(device->CreateVertexShader(vertexBytes.data(), vertexBytes.size(), nullptr, vertex.put()), "Create fixture VS");
	CheckResult(device->CreatePixelShader(motionBytes.data(), motionBytes.size(), nullptr, motionPixel.put()), "Create fixture MRT PS");
	CheckResult(device->CreatePixelShader(colorBytes.data(), colorBytes.size(), nullptr, colorPixel.put()), "Create color-only fixture PS");
	const auto color = MakeTarget(device.get(), TextureDesc(rgba32.dxgi));
	const auto colorReadback = MakeReadback(device.get(), rgba32);
	StateChecks states;
	const std::array blends{ MakeBlends(device.get(), true, states), MakeBlends(device.get(), false, states) };
	CheckAliasScope(states, device.get(), context.get(), color, blends[0].motion.get());

	const D3D11_VIEWPORT viewport{ 0, 0, extent, extent, 0, 1 };
	D3D11_RASTERIZER_DESC rasterDesc{};
	rasterDesc.FillMode = D3D11_FILL_SOLID;
	rasterDesc.CullMode = D3D11_CULL_NONE;
	rasterDesc.DepthClipEnable = TRUE;
	com_ptr<ID3D11RasterizerState> raster;
	CheckResult(device->CreateRasterizerState(&rasterDesc, raster.put()), "Create raster state");
	context->RSSetState(raster.get());
	context->RSSetViewports(1, &viewport);
	context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
	context->VSSetShader(vertex.get(), nullptr, 0);
	const auto fixtureBuffer = MakeConstantBuffer(device.get(), sizeof(ProbeInput));
	const auto frameBuffer = MakeConstantBuffer(device.get(), sizeof(Frame));
	auto* buffer = fixtureBuffer.get();
	context->PSSetConstantBuffers(0, 1, &buffer);
	buffer = frameBuffer.get();
	context->PSSetConstantBuffers(12, 1, &buffer);
	auto Draw = [&](const Target* motion, ID3D11BlendState* blend) {
		ID3D11RenderTargetView* views[]{ color.view.get(), motion ? motion->view.get() : nullptr };
		context->ClearRenderTargetView(views[0], backgroundColor.data());
		if (motion) { context->ClearRenderTargetView(views[1], backgroundMotion.data()); }
		context->OMSetRenderTargets(motion ? 2 : 1, views, nullptr);
		context->OMSetBlendState(blend, nullptr, ~0u);
		context->PSSetShader(motion ? motionPixel.get() : colorPixel.get(), nullptr, 0);
		context->Draw(3, 0);
		context->OMSetRenderTargets(0, nullptr, nullptr);
	};

	std::ofstream pixels(evidence / "pixels.csv");
	pixels.exceptions(std::ios::badbit | std::ios::failbit);
	pixels << "format,blend,case,coverage,raw_x,raw_y,expected_x,expected_y,actual_x,actual_y,expected_z,expected_w,actual_z,actual_w,"
		"legacy_r,legacy_g,legacy_b,legacy_a,mrt_r,mrt_g,mrt_b,mrt_a,rt0_pass,rt1_pass\n" << std::setprecision(9);
	const auto cases = Cases();
	unsigned drawCases = 0, drawFailed = 0, testedFormats = 0;
	for (const auto& format : formats) {
		UINT support = 0;
		CheckResult(device->CheckFormatSupport(format.dxgi, &support), "Check motion RTV format support");
		std::cout << "FORMAT " << format.name << " flags=0x" << std::hex << support << std::dec << '\n';
		if (!(support & D3D11_FORMAT_SUPPORT_RENDER_TARGET)) {
			std::cout << "STATE SKIP unsupported RTV " << format.name << '\n';
			continue;
		}
		const auto motion = MakeTarget(device.get(), TextureDesc(format.dxgi));
		const auto blendable = (support & D3D11_FORMAT_SUPPORT_BLENDABLE) != 0;
		const auto compatible = Compatible(device.get(), color, motion);
		states.Check(compatible == blendable, std::string(format.name) + " gate matches actual WARP blend support");
		if (!blendable) { continue; }
		++testedFormats;
		const auto motionReadback = MakeReadback(device.get(), format);
		if (format.dxgi == rg16.dxgi) { CheckTargetRejection(states, device.get(), color, motion); }
		if (format.dxgi == rgba32.dxgi) {
			// Fault control: use the OLD blend state on MRT; it must not accidentally satisfy the oracle.
			const auto input = cases.front().input;
			const auto frame = MakeFrame(cases.front());
			context->UpdateSubresource(fixtureBuffer.get(), 0, nullptr, &input, 0, 0);
			context->UpdateSubresource(frameBuffer.get(), 0, nullptr, &frame, 0, 0);
			Draw(&motion, blends[0].base.get());
			const auto wrong = ReadPixel(context.get(), motion, motionReadback.get(), format);
			const auto expectedX = std::lerp(static_cast<double>(backgroundMotion[0]), cases.front().rawMotion[0], static_cast<double>(input.color[3]));
			states.Check(!Near(wrong[0], expectedX, 1e-5), "fault control: legacy color blend on MRT changes RT1 XY result");
		}
		for (const auto& test : cases) {
			const auto frame = MakeFrame(test);
			context->UpdateSubresource(fixtureBuffer.get(), 0, nullptr, &test.input, 0, 0);
			context->UpdateSubresource(frameBuffer.get(), 0, nullptr, &frame, 0, 0);
			const double coverage = test.writesMotion ? test.input.color[3] : 0;
			const double expectedX = std::lerp(static_cast<double>(backgroundMotion[0]), test.rawMotion[0], coverage);
			const double expectedY = std::lerp(static_cast<double>(backgroundMotion[1]), test.rawMotion[1], coverage);
			for (const auto& blend : blends) {
				Draw(nullptr, blend.base.get());
				const auto legacy = ReadPixel(context.get(), color, colorReadback.get(), rgba32);
				Draw(&motion, blend.motion.get());
				const auto withMotion = ReadPixel(context.get(), color, colorReadback.get(), rgba32);
				const auto actual = ReadPixel(context.get(), motion, motionReadback.get(), format);
				bool rt0 = legacy == withMotion && withMotion[3] == backgroundColor[3];
				const double destFactor = blend.additive ? 1.0 : 1.0 - test.input.color[3];
				for (unsigned component = 0; component < 3; ++component) {
					rt0 &= Near(withMotion[component], test.input.color[component] + backgroundColor[component] * destFactor, 1e-6);
				}
				const double tolerance = test.writesMotion ? (format.half ? 2e-4 : 1e-6) : 0;
				const bool rt1 = Near(actual[0], expectedX, tolerance) && Near(actual[1], expectedY, tolerance) &&
					(format.channels == 2 || (actual[2] == backgroundMotion[2] && actual[3] == backgroundMotion[3]));
				++drawCases;
				if (!rt0 || !rt1) {
					++drawFailed;
					std::cerr << "FAIL " << format.name << ' ' << blend.name << ' ' << test.name << " RT0=" << rt0 << " RT1=" << rt1
						<< " expected XY=" << expectedX << ',' << expectedY << " actual=" << actual[0] << ',' << actual[1] << '\n';
				}
				pixels << format.name << ',' << blend.name << ',' << test.name << ',' << coverage << ',' << test.rawMotion[0] << ',' << test.rawMotion[1]
					<< ',' << expectedX << ',' << expectedY << ',' << actual[0] << ',' << actual[1];
				if (format.channels == 4) { pixels << ',' << backgroundMotion[2] << ',' << backgroundMotion[3] << ',' << actual[2] << ',' << actual[3]; }
				else { pixels << ",,,,"; }
				for (float channel : legacy) { pixels << ',' << channel; }
				for (float channel : withMotion) { pixels << ',' << channel; }
				pixels << ',' << rt0 << ',' << rt1 << '\n';
			}
		}
	}
	pixels.close();
	states.Check(testedFormats == formats.size(), "all four native signed motion RTV formats exercised");
	context->ClearState();
	context->Flush();
	const unsigned debugFailures = CheckDebugMessages(queue.get(), evidence / "d3d-debug.txt");
	const bool pass = drawFailed == 0 && states.failed == 0 && debugFailures == 0;
	std::cout << "SCENE_MOTION=" << (pass ? "PASS" : "FAIL") << " FIXED_CASES=" << cases.size() << " FORMATS=" << testedFormats
		<< " BLENDS=" << blends.size() << " DRAW_CASES=" << drawCases << " DRAW_FAILED=" << drawFailed
		<< " STATE_CHECKS=" << states.count << " STATE_FAILED=" << states.failed << " DEBUG_FAILURES=" << debugFailures << '\n';
	return pass ? 0 : 2;
} catch (const std::exception& error) {
	std::cerr << "SCENE_MOTION_ERROR: " << error.what() << '\n';
	return 1;
}
