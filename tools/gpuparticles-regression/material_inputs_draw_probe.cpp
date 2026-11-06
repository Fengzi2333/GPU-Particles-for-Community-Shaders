#define NOMINMAX
#include "GPUParticlesMaterial.h"
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <fstream>
#include <iterator>
#include <map>
#include <stdexcept>
#include <string>
#include <vector>
#include <wrl/client.h>
using Microsoft::WRL::ComPtr;
struct V
{
	float x, y, z, w;
};
struct U
{
	unsigned x, y, z, w;
};
// Deliberate engine-free mirror of GPUParticles::EmitterRenderData. Every offset and
// total size is compared below to reflection of the actual production HLSL struct.
struct RenderData
{
	V sizeKeys[4], colorKeys[4], position, softParams;
	U slotParams;
	V uvScale, lightParams, materialBaseOpacity, materialEmission, materialParams;
	U materialTextureIndices;
};
static_assert(sizeof(RenderData) == 272);
static void HR(HRESULT h)
{
	if (FAILED(h)) {
		std::printf("HRESULT=%08x\n", unsigned(h));
		throw std::runtime_error("D3D11/reflection failure");
	}
}
static std::vector<char> Read(const char* path)
{
	std::ifstream f(path, std::ios::binary);
	std::vector<char> b((std::istreambuf_iterator<char>(f)), {});
	if (b.empty())
		throw std::runtime_error("missing bytecode");
	return b;
}
int main(int argc, char** argv)
try {
	if (argc < 4)
		return 2;
	const bool inject = argc > 4;
	int checks = 0, failed = 0;
	auto check = [&](bool ok, const char* name) {++checks;if(!ok){++failed;std::printf("FAIL %s\n",name);} };
	const auto vsCode = Read(argv[1]), psCode = Read(argv[2]), layoutCode = Read(argv[3]);
	ComPtr<ID3D11ShaderReflection> reflection;
	HR(D3DReflect(layoutCode.data(), layoutCode.size(), IID_PPV_ARGS(&reflection)));
	auto* layout = reflection->GetConstantBufferByName("LayoutProof")->GetVariableByName("layout");
	D3D11_SHADER_VARIABLE_DESC vd{};
	HR(layout->GetDesc(&vd));
	check(vd.Size == sizeof(RenderData), "production HLSL reflected stride is 272B");
	struct Member
	{
		const char* name;
		size_t offset;
	};
	const Member members[] = { { "sizeKeys", offsetof(RenderData, sizeKeys) }, { "colorKeys", offsetof(RenderData, colorKeys) }, { "position", offsetof(RenderData, position) }, { "softParams", offsetof(RenderData, softParams) }, { "slotParams", offsetof(RenderData, slotParams) }, { "uvScale", offsetof(RenderData, uvScale) }, { "lightParams", offsetof(RenderData, lightParams) }, { "materialBaseOpacity", offsetof(RenderData, materialBaseOpacity) }, { "materialEmission", offsetof(RenderData, materialEmission) }, { "materialParams", offsetof(RenderData, materialParams) }, { "materialTextureIndices", offsetof(RenderData, materialTextureIndices) } };
	for (const auto& member : members) {
		D3D11_SHADER_TYPE_DESC td{};
		HR(layout->GetType()->GetMemberTypeByName(member.name)->GetDesc(&td));
		check(td.Offset == member.offset, member.name);
	}
	// Verify actual PS bindings too, not merely matching handwritten resource slots.
	HR(D3DReflect(psCode.data(), psCode.size(), IID_PPV_ARGS(reflection.ReleaseAndGetAddressOf())));
	for (const auto& binding : std::array<std::pair<const char*, unsigned>, 5>{ { { "emitterRenderData", 1 }, { "particleTextures", 0 }, { "materialBaseColorTextures", 20 }, { "materialOpacityTextures", 21 }, { "materialEmissionTextures", 23 } } }) {
		D3D11_SHADER_INPUT_BIND_DESC desc{};
		HR(reflection->GetResourceBindingDescByName(binding.first, &desc));
		check(desc.BindPoint == binding.second, binding.first);
	}
	// Optical-depth texture may be optimized out of the real display PS: it intentionally
	// does not drive display coverage or a scene shadow. The separate helper probe tests tau.
	ComPtr<ID3D11Device> d;
	ComPtr<ID3D11DeviceContext> c;
	HR(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &d, nullptr, &c));
	ComPtr<ID3D11VertexShader> vs;
	ComPtr<ID3D11PixelShader> ps;
	HR(d->CreateVertexShader(vsCode.data(), vsCode.size(), nullptr, &vs));
	HR(d->CreatePixelShader(psCode.data(), psCode.size(), nullptr, &ps));
	auto buffer = [&](UINT bytes, UINT flags, UINT stride, const void* data) {D3D11_BUFFER_DESC bd{};bd.ByteWidth=bytes;bd.BindFlags=flags;bd.Usage=D3D11_USAGE_DEFAULT;if(stride){bd.MiscFlags=D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;bd.StructureByteStride=stride;}D3D11_SUBRESOURCE_DATA initial{data,0,0};ComPtr<ID3D11Buffer>b;HR(d->CreateBuffer(&bd,data?&initial:nullptr,&b));return b; };
	const std::array<unsigned, 4> control = { inject ? 1u : 0u, 0, 0, 0 };
	auto drawControl = buffer(16, D3D11_BIND_CONSTANT_BUFFER, 0, control.data());
	auto frame = buffer(16, D3D11_BIND_CONSTANT_BUFFER, 0, nullptr);
	std::vector<unsigned> zeros(16384);
	auto zeroCB = buffer(65536, D3D11_BIND_CONSTANT_BUFFER, 0, zeros.data());
	auto* zero = zeroCB.Get();
	for (UINT slot : { 5u, 6u, 12u }) c->PSSetConstantBuffers(slot, 1, &zero);  // fog disabled, no lighting inputs
	auto* controlCB = drawControl.Get();
	c->VSSetConstantBuffers(0, 1, &controlCB);
	auto* frameCB = frame.Get();
	c->PSSetConstantBuffers(1, 1, &frameCB);
	auto table = buffer(sizeof(RenderData) * 2, D3D11_BIND_SHADER_RESOURCE, sizeof(RenderData), nullptr);
	ComPtr<ID3D11ShaderResourceView> tableView;
	HR(d->CreateShaderResourceView(table.Get(), nullptr, &tableView));
	auto* tv = tableView.Get();
	c->PSSetShaderResources(1, 1, &tv);
	c->VSSetShaderResources(1, 1, &tv);
	auto texture = [&](std::array<V, 2> pixels) {D3D11_TEXTURE2D_DESC td{};td.Width=td.Height=td.MipLevels=1;td.ArraySize=2;td.Format=DXGI_FORMAT_R32G32B32A32_FLOAT;td.SampleDesc.Count=1;td.Usage=D3D11_USAGE_IMMUTABLE;td.BindFlags=D3D11_BIND_SHADER_RESOURCE;D3D11_SUBRESOURCE_DATA data[2]={{&pixels[0],sizeof(V),0},{&pixels[1],sizeof(V),0}};ComPtr<ID3D11Texture2D>t;ComPtr<ID3D11ShaderResourceView>v;HR(d->CreateTexture2D(&td,data,&t));HR(d->CreateShaderResourceView(t.Get(),nullptr,&v));return v; };
	auto sprite = texture({ V{ .3f, .15f, .075f, .5f }, V{ .1f, .2f, .3f, .4f } });
	std::array<ComPtr<ID3D11ShaderResourceView>, 4> material = { texture({ V{ .5f, .25f, .75f, 0 }, V{ 1, 0, 0, 1 } }), texture({ V{ .5f, .9f, .1f, 0 }, V{ .25f, 1, 1, 1 } }), texture({ V{ .2f, 1, 0, 0 }, V{ .8f, 0, 1, 1 } }), texture({ V{ .1f, .2f, .3f, 0 }, V{ 0, .4f, 1, 1 } }) };
	auto* spriteView = sprite.Get();
	c->PSSetShaderResources(0, 1, &spriteView);
	ID3D11ShaderResourceView* materialViews[4];
	for (size_t i = 0; i < 4; ++i) materialViews[i] = material[i].Get();
	c->PSSetShaderResources(20, 4, materialViews);
	D3D11_SAMPLER_DESC sd{};
	sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
	sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
	sd.MaxLOD = D3D11_FLOAT32_MAX;
	ComPtr<ID3D11SamplerState> sampler;
	HR(d->CreateSamplerState(&sd, &sampler));
	auto* sm = sampler.Get();
	c->PSSetSamplers(1, 1, &sm);
	D3D11_TEXTURE2D_DESC rtDesc{};
	rtDesc.Width = 2;
	rtDesc.Height = 1;
	rtDesc.MipLevels = rtDesc.ArraySize = rtDesc.SampleDesc.Count = 1;
	rtDesc.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
	rtDesc.BindFlags = D3D11_BIND_RENDER_TARGET;
	ComPtr<ID3D11Texture2D> rt, staging;
	HR(d->CreateTexture2D(&rtDesc, nullptr, &rt));
	ComPtr<ID3D11RenderTargetView> rtv;
	HR(d->CreateRenderTargetView(rt.Get(), nullptr, &rtv));
	rtDesc.BindFlags = 0;
	rtDesc.Usage = D3D11_USAGE_STAGING;
	rtDesc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
	HR(d->CreateTexture2D(&rtDesc, nullptr, &staging));
	D3D11_RASTERIZER_DESC rd{};
	rd.FillMode = D3D11_FILL_SOLID;
	rd.CullMode = D3D11_CULL_NONE;
	rd.DepthClipEnable = TRUE;
	ComPtr<ID3D11RasterizerState> rasterizer;
	HR(d->CreateRasterizerState(&rd, &rasterizer));
	c->RSSetState(rasterizer.Get());
	D3D11_VIEWPORT viewport{ 0, 0, 2, 1, 0, 1 };
	c->RSSetViewports(1, &viewport);
	auto* target = rtv.Get();
	c->OMSetRenderTargets(1, &target, nullptr);
	c->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
	c->VSSetShader(vs.Get(), nullptr, 0);
	c->PSSetShader(ps.Get(), nullptr, 0);
	std::array<RenderData, 2> independent{};
	independent[0].colorKeys[0] = { .8f, .4f, .2f, .5f };
	independent[1].colorKeys[0] = { .1f, .9f, .3f, .8f };
	for (unsigned i = 0; i < 2; ++i) {
		independent[i].slotParams = { i, i, 0, 0 };
		independent[i].uvScale = { 1, 1, 0, 0 };
		independent[i].lightParams = { 0, 0, 100, 0 };
		independent[i].materialParams = { 7, 2, 0, 0 };
	}
	independent[0].materialBaseOpacity = { .2f, .4f, .6f, .3f };
	independent[0].materialEmission = { 0, 0, 1, .3f };
	independent[0].materialTextureIndices = { 0, 1, 1, 0 };
	independent[1].materialBaseOpacity = { .8f, .1f, .2f, .6f };
	independent[1].materialEmission = { 0, 1, 1, 2 };
	independent[1].materialTextureIndices = { 1, 0, 0, 1 };
	auto draw = [&](const std::array<RenderData, 2>& data, unsigned flags, const std::array<V, 2>& expected, const char* name) {
		const std::array<unsigned, 4> frameData = { 0, 0, 0, flags };
		c->UpdateSubresource(frame.Get(), 0, nullptr, frameData.data(), 0, 0);
		c->UpdateSubresource(table.Get(), 0, nullptr, data.data(), 0, 0);
		const float clear[4] = { -9, -9, -9, -9 };
		c->ClearRenderTargetView(rtv.Get(), clear);
		c->DrawInstanced(6, 2, 0, 0);
		c->CopyResource(staging.Get(), rt.Get());
		D3D11_MAPPED_SUBRESOURCE map{};
		HR(c->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &map));
		const auto* pixels = static_cast<const V*>(map.pData);
		for (unsigned i = 0; i < 2; ++i)
			for (unsigned channel = 0; channel < 4; ++channel) {
				float got = (&pixels[i].x)[channel], want = (&expected[i].x)[channel];
				++checks;
				if (!std::isfinite(got) || std::abs(got - want) > 1e-8f + 2e-5f * std::abs(want)) {
					++failed;
					std::printf("FAIL %s emitter=%u channel=%u got=%.8f expected=%.8f\n", name, i, channel, got, want);
				}
			}
		c->Unmap(staging.Get(), 0);
	};
	const unsigned baseline = 1u << 15, textureColor = 1u << 24;
	// Hand-computed expectations, never calling the production shader's formula helpers.
	const std::array<V, 2> emitterInput = { V{ .025f, .05f, .1125f, .125f }, V{ .32f, .84f, .88f, .4f } };
	const std::array<V, 2> textureInput = { V{ .0625f, .03125f, .13125f, .125f }, V{ .4f, .8f, .8f, .4f } };
	draw(independent, baseline, emitterInput, "two emitters: constant color and direct opacity samples");
	draw(independent, baseline | textureColor, textureInput, "global BaseColor texture switch does not select emission");
	auto data = independent;
	data[0].materialBaseOpacity.w = 0;
	draw(data, baseline, emitterInput, "valid opacity texture ignores zero fallback");
	data[0].materialTextureIndices.y = ~0u;
	draw(data, baseline, { V{ 0, 0, 0, 0 }, emitterInput[1] }, "zero opacity fallback blocks emission");
	data = independent;
	for (auto& emitter : data) emitter.materialTextureIndices = { ~0u, ~0u, ~0u, ~0u };
	draw(data, baseline, { V{ .03f, .06f, .135f, .15f }, V{ .384f, 1.008f, 1.056f, .48f } }, "missing or failed inputs use constants");
	draw(independent, baseline | (2u << 17) | (1u << 19), { V{ 0, 1, 0, 1 }, V{ 0, 1, 0, 1 } }, "unified stage compose oracle judges new inputs");
	// Actual production CPU parser/adapter feeds these PS cases, not handwritten flags.
	using Fields = std::map<std::string, std::string>;
	auto configure = [&](RenderData& output, const Fields& fields, const char* oldStrength, bool curve, U slices, bool spriteAvailable = true) {
		auto m = GPUParticlesMaterial::Parse([&](const char* key) -> const char* {auto it=fields.find(key);return it==fields.end()?nullptr:it->second.c_str(); }, [](const char*) {});
		GPUParticlesMaterial::Adapt(m, oldStrength, curve, [](const char*) {});
		output.materialBaseOpacity = { m.baseColor[0], m.baseColor[1], m.baseColor[2], m.opacity };
		output.materialEmission = { m.emissionColor[0], m.emissionColor[1], m.emissionColor[2], m.emissionStrength };
		output.materialParams = { m.opticalDepth, float(GPUParticlesMaterial::SourceFlags(m, spriteAvailable)), 0, 0 };
		output.materialTextureIndices = slices;
	};
	const U missing{ ~0u, ~0u, ~0u, ~0u };
	auto mapped = independent;
	configure(mapped[0], {}, "0.5", true, missing);
	configure(mapped[1], {}, "0.25", true, missing);
	const std::array<V, 2> emitterColor = { V{ .3f, .15f, .075f, .25f }, V{ .04f, .36f, .12f, .32f } };
	const std::array<V, 2> spriteColor = { V{ .225f, .1125f, .05625f, .25f }, V{ .1f, .2f, .3f, .32f } };
	draw(mapped, baseline, emitterColor, "old RGB curve/A/Emissive adapted into single compose");
	draw(mapped, baseline | textureColor, spriteColor, "prepared old RGB decoded straight before unified compose");
	data = independent;
	data[1] = mapped[1];
	draw(data, baseline, { emitterInput[0], emitterColor[1] }, "same frame: new and mapped inputs");
	draw(data, baseline | textureColor, { textureInput[0], spriteColor[1] }, "same frame source switch: mapped and new inputs");
	Fields fields{ { "BaseColorTexture", "" }, { "OpacityTexture", "" }, { "Opacity", "0.3" }, { "BaseColor", "0.2,0.4,0.6" }, { "EmissionStrength", "2" } };
	data = independent;
	configure(data[0], fields, "3", false, missing);
	configure(data[1], fields, "3", false, missing);
	draw(data, baseline, { V{ .09f, .18f, .27f, .15f }, V{ .144f, .288f, .432f, .24f } }, "unset emission follows pre-light base, not white");
	fields["EmissionColor"] = "0,0,0";
	configure(data[0], fields, "3", false, missing);
	configure(data[1], fields, "3", false, missing);
	draw(data, baseline, { V{ .03f, .06f, .09f, .15f }, V{ .048f, .096f, .144f, .24f } }, "explicit black emission never falls through");
	fields["EmissionColorSource"] = "Texture";
	fields["EmissionTexture"] = "missing.dds";
	configure(data[0], fields, "3", false, missing);
	configure(data[1], fields, "3", false, missing);
	draw(data, baseline, { V{ .03f, .06f, .09f, .15f }, V{ .048f, .096f, .144f, .24f } }, "failed emission texture falls to explicit black");
	fields["EmissionColor"] = "";
	configure(data[0], fields, "3", false, missing);
	configure(data[1], fields, "3", false, missing);
	draw(data, baseline, { V{ .09f, .18f, .27f, .15f }, V{ .144f, .288f, .432f, .24f } }, "failed emission texture and empty color fall to base");
	configure(data[0], fields, "3", false, { ~0u, ~0u, ~0u, 0 });
	configure(data[1], fields, "3", false, { ~0u, ~0u, ~0u, 1 });
	draw(data, baseline, { V{ .06f, .12f, .18f, .15f }, V{ .048f, .288f, .624f, .24f } }, "emission texture supplies color directly, not multiplied by fallback");
	fields["EmissionColorSource"] = "Emitter";
	configure(data[0], fields, "3", false, { ~0u, ~0u, ~0u, 0 });
	configure(data[1], fields, "3", false, { ~0u, ~0u, ~0u, 1 });
	draw(data, baseline, { V{ .09f, .18f, .27f, .15f }, V{ .144f, .288f, .432f, .24f } }, "Emitter source explicitly disables available emission texture");
	fields["EmissionStrength"] = "0";
	fields["Mode"] = "Legacy";
	configure(data[0], fields, "3", false, missing);
	configure(data[1], fields, "3", false, missing);
	draw(data, baseline, { V{ .03f, .06f, .09f, .15f }, V{ .048f, .096f, .144f, .24f } }, "explicit zero wins over old Emissive; deprecated Mode ignores no fields");
	// Old source re-prepared as straight RGB (t20) when a new opacity binding replaces A.
	data = mapped;
	Fields opacityOnly{ { "OpacityTexture", "new.dds" } };
	configure(data[0], opacityOnly, nullptr, true, { 0, 1, ~0u, ~0u });
	configure(data[1], opacityOnly, nullptr, true, { 1, 0, ~0u, ~0u });
	draw(data, baseline | textureColor, { V{ .0625f, .03125f, .09375f, .125f }, V{ .4f, 0, 0, .4f } }, "old RGB plus new opacity: no old alpha reapplied");
	// New color RGB (including A=0 texels) with inherited old alpha.
	Fields baseOnly{ { "BaseColorTexture", "new.dds" } };
	configure(data[0], baseOnly, nullptr, true, { 0, ~0u, ~0u, ~0u });
	configure(data[1], baseOnly, nullptr, true, { 1, ~0u, ~0u, ~0u });
	draw(data, baseline | textureColor, { V{ .125f, .0625f, .1875f, .25f }, V{ .32f, 0, 0, .32f } }, "new RGB alpha ignored while old A remains bound");
	// A valid black emission sample is data, even with a nonblack fallback/base.
	fields = { { "BaseColorTexture", "" }, { "OpacityTexture", "" }, { "Opacity", "0.3" }, { "BaseColor", "0.2,0.4,0.6" }, { "EmissionStrength", "2" }, { "EmissionColorSource", "Texture" }, { "EmissionColor", "1,0,0" } };
	configure(data[0], fields, nullptr, false, { ~0u, ~0u, ~0u, 0 });
	configure(data[1], fields, nullptr, false, { ~0u, ~0u, ~0u, 1 });
	auto blackEmission = texture({ V{ 0, 0, 0, 1 }, V{ 0, 0, 0, 0 } });
	auto* blackView = blackEmission.Get();
	c->PSSetShaderResources(23, 1, &blackView);
	draw(data, baseline, { V{ .03f, .06f, .09f, .15f }, V{ .048f, .096f, .144f, .24f } }, "valid black emission texture never falls back");
	c->PSSetShaderResources(23, 1, &materialViews[3]);
	fields.erase("EmissionColor");
	fields["EmissionColorSource"] = "Emitter";
	fields["BaseColorTexture"] = "new.dds";
	configure(data[0], fields, nullptr, false, { 0, ~0u, ~0u, ~0u });
	configure(data[1], fields, nullptr, false, { 1, ~0u, ~0u, ~0u });
	draw(data, baseline, { V{ .09f, .18f, .27f, .15f }, V{ .144f, .288f, .432f, .24f } }, "base-linked emission follows emitter selection before lighting");
	draw(data, baseline | textureColor, { V{ .225f, .1125f, .3375f, .15f }, V{ .72f, 0, 0, .24f } }, "base-linked emission follows texture only when its color is unset");
	data = mapped;
	configure(data[0], {}, "0.5", false, missing);
	configure(data[1], {}, "0.25", false, missing);
	draw(data, baseline, { V{ .375f, .375f, .375f, .25f }, V{ .4f, .4f, .4f, .32f } }, "unconfigured white curve does not become authored emitter RGB");
	// Noncentral UV proves old radial coverage is a source, not constant multiplication.
	const std::array<unsigned, 4> quarter = { inject ? 1u : 0u, 1, 0, 0 };
	c->UpdateSubresource(drawControl.Get(), 0, nullptr, quarter.data(), 0, 0);
	fields = { { "Opacity", "0.3" } };
	configure(data[0], fields, nullptr, true, missing, false);
	configure(data[1], fields, nullptr, true, missing, false);
	draw(data, baseline, { V{ .1f, .05f, .025f, .125f }, V{ .02f, .18f, .06f, .2f } }, "old radial source ignores fallback opacity scalar");
	fields["OpacityTexture"] = "";
	configure(data[0], fields, nullptr, true, missing, false);
	configure(data[1], fields, nullptr, true, missing, false);
	draw(data, baseline, { V{ .12f, .06f, .03f, .15f }, V{ .024f, .216f, .072f, .24f } }, "empty opacity key explicitly unbinds radial source");
	fields["OpacityTexture"] = "../bad.dds";
	configure(data[0], fields, nullptr, true, missing, false);
	configure(data[1], fields, nullptr, true, missing, false);
	draw(data, baseline, { V{ .12f, .06f, .03f, .15f }, V{ .024f, .216f, .072f, .24f } }, "invalid opacity source falls back, never inherits radial");
	c->UpdateSubresource(drawControl.Get(), 0, nullptr, control.data(), 0, 0);
	// Real bilinear prepared edge, plus alpha below the old diagnostic recovery epsilon.
	D3D11_TEXTURE2D_DESC filteredDesc{};
	filteredDesc.Width = 2;
	filteredDesc.Height = filteredDesc.MipLevels = 1;
	filteredDesc.ArraySize = 2;
	filteredDesc.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
	filteredDesc.SampleDesc.Count = 1;
	filteredDesc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
	const V filteredPixels[4] = { { .8f, 0, 0, .8f }, { 0, .1f, 0, .1f }, { .2e-6f, .4e-6f, .6e-6f, 1e-6f }, { .2e-6f, .4e-6f, .6e-6f, 1e-6f } };
	D3D11_SUBRESOURCE_DATA filteredData[2] = { { filteredPixels, sizeof(V) * 2, 0 }, { filteredPixels + 2, sizeof(V) * 2, 0 } };
	ComPtr<ID3D11Texture2D> filteredSprite;
	ComPtr<ID3D11ShaderResourceView> filteredView;
	HR(d->CreateTexture2D(&filteredDesc, filteredData, &filteredSprite));
	HR(d->CreateShaderResourceView(filteredSprite.Get(), nullptr, &filteredView));
	auto* filtered = filteredView.Get();
	c->PSSetShaderResources(0, 1, &filtered);
	draw(mapped, baseline | textureColor, { V{ .3f, .0375f, 0, .225f }, V{ .2e-6f, .4e-6f, .6e-6f, .8e-6f } }, "old bilinear premultiplied edge and faint-alpha energy preserved");
	c->PSSetShaderResources(0, 1, &spriteView);
	std::printf("MATERIAL_INPUTS_DRAW checks=%d failed=%d faultIndex=%u\n", checks, failed, inject ? 1u : 0u);
	return failed ? 1 : 0;
} catch (const std::exception& e) {
	std::printf("ERROR %s\n", e.what());
	return 2;
}
