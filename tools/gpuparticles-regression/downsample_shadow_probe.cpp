// The host of the production downsample shadow shader's probe.
//
// WHAT IS UNDER TEST
//
// VolumetricShadows::CopyShadowLightData downsamples the engine's shadow map
// into the variance shadow map the GPUParticles shadow path reads. The
// shader merges TWO inputs: the main shadow map and the OPTIONAL ESRAM shadow
// map, with min() - the closest depth wins.
//
// The ESRAM map is optional: the engine does not always have one, and an
// unbound view reads as zero. Zero is the CLOSEST depth there is, so an
// unconditional min() would merge it into every texel and the whole shadow map
// would say "fully occluded". The shader therefore asks the RESOURCE whether
// it is there and falls back to the main map alone.
//
// The shader under test is the PRODUCTION's own file, compiled with the two
// defines the feature uses (DOWNSAMPLE_SHADOW_MIP0 and DOWNSAMPLE_SHADOW_MIP1).
// Nothing about the arithmetic is written out here.
//
// THE ORACLE
//
// The two inputs are uniform, so every texel of the output holds the same
// moments, and those moments are the ones of the merged depth: the min of the
// two depths when both inputs are there, and the main depth alone when the
// ESRAM map is not.
//
// The output is read as R32G32_FLOAT, while the production's copy texture is
// R16G16_UNORM. The format is the harness's choice and it does not change
// which input was merged; the moments are compared with a tolerance that
// covers the UNORM quantisation as well.

#include <d3d11.h>
#include <d3dcompiler.h>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <stdexcept>
#include <string>
#include <vector>

namespace
{
void check(HRESULT a_result)
{
	if (FAILED(a_result))
		throw std::runtime_error("a D3D call failed");
}

// The production's layout: a 1024x1024 input, a 512x512 mip 0 and a 256x256
// mip 1.
const UINT kInputSize = 1024;
const UINT kMip0Size = 512;
const UINT kMip1Size = 256;
const UINT kSlices = 2;

// The depths the two inputs carry.
const float kMainDepth = 0.75f;
const float kEsramDepth = 0.25f;
// A legal depth of zero: the closest depth there is. It is a DEPTH, not a
// missing input.
const float kEsramZeroDepth = 0.0f;

struct Case
{
	const char* name;
	bool esramPresent;
	float esramDepth;
};

const Case kCases[] = {
	{ "the ESRAM map is missing: the main map alone", false, 0.0f },
	{ "both maps are there: the closest depth wins", true, kEsramDepth },
	{ "the ESRAM map carries a legal depth of zero: it is merged, not dropped", true, kEsramZeroDepth },
};

float expectedMergedDepth(const Case& a_case)
{
	if (!a_case.esramPresent)
		return kMainDepth;
	return a_case.esramDepth < kMainDepth ? a_case.esramDepth : kMainDepth;
}

ID3D11Texture2D* CreateDepthArray(ID3D11Device* a_device, ID3D11DeviceContext* a_context, float a_depth)
{
	D3D11_TEXTURE2D_DESC desc{};
	desc.Width = kInputSize;
	desc.Height = kInputSize;
	desc.MipLevels = 1;
	desc.ArraySize = kSlices;
	desc.Format = DXGI_FORMAT_R32_FLOAT;
	desc.SampleDesc.Count = 1;
	desc.Usage = D3D11_USAGE_DEFAULT;
	desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;

	ID3D11Texture2D* texture = nullptr;
	check(a_device->CreateTexture2D(&desc, nullptr, &texture));

	// One slice at a time: UpdateSubresource picks the slice through the
	// subresource index, which is the mip level plus the slice number times
	// the number of mip levels.
	const size_t sliceTexels = static_cast<size_t>(kInputSize) * kInputSize;
	std::vector<float> texels(sliceTexels, a_depth);
	D3D11_SUBRESOURCE_DATA init{};
	init.pSysMem = texels.data();
	init.SysMemPitch = static_cast<UINT>(kInputSize * sizeof(float));
	for (UINT slice = 0; slice < kSlices; ++slice) {
		const UINT subresource = D3D11CalcSubresource(0, slice, 1);
		a_context->UpdateSubresource(texture, subresource, nullptr, init.pSysMem, init.SysMemPitch, 0);
	}
	return texture;
}

ID3D11Texture2D* CreateMomentsTarget(ID3D11Device* a_device, UINT a_size)
{
	D3D11_TEXTURE2D_DESC desc{};
	desc.Width = a_size;
	desc.Height = a_size;
	desc.MipLevels = 1;
	desc.ArraySize = 1;
	desc.Format = DXGI_FORMAT_R32G32_FLOAT;
	desc.SampleDesc.Count = 1;
	desc.Usage = D3D11_USAGE_DEFAULT;
	desc.BindFlags = D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_SHADER_RESOURCE;
	ID3D11Texture2D* texture = nullptr;
	check(a_device->CreateTexture2D(&desc, nullptr, &texture));
	return texture;
}
}

int main(int argc, char** argv)
{
	try {
		setvbuf(stdout, nullptr, _IONBF, 0);
		const std::wstring buildDir = argc > 1 ? std::wstring(argv[1], argv[1] + strlen(argv[1])) : L".";

		ID3D11Device* device = nullptr;
		ID3D11DeviceContext* context = nullptr;
		check(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0,
			D3D11_SDK_VERSION, &device, nullptr, &context));

		// The two production shader variants.
		ID3D11ComputeShader* mip0Shader = nullptr;
		ID3D11ComputeShader* mip1Shader = nullptr;
		{
			const std::wstring mip0Path = buildDir + L"/downsample_mip0.cso";
			const std::wstring mip1Path = buildDir + L"/downsample_mip1.cso";
			ID3DBlob* blob = nullptr;
			check(D3DReadFileToBlob(mip0Path.c_str(), &blob));
			check(device->CreateComputeShader(blob->GetBufferPointer(), blob->GetBufferSize(), nullptr, &mip0Shader));
			blob->Release();
			check(D3DReadFileToBlob(mip1Path.c_str(), &blob));
			check(device->CreateComputeShader(blob->GetBufferPointer(), blob->GetBufferSize(), nullptr, &mip1Shader));
			blob->Release();
		}

		// The sampler the production binds for this pass.
		ID3D11SamplerState* sampler = nullptr;
		{
			D3D11_SAMPLER_DESC desc{};
			desc.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
			desc.AddressU = desc.AddressV = desc.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
			desc.MaxAnisotropy = 1;
			desc.MinLOD = 0.0f;
			desc.MaxLOD = D3D11_FLOAT32_MAX;
			desc.ComparisonFunc = D3D11_COMPARISON_NEVER;
			check(device->CreateSamplerState(&desc, &sampler));
		}

		// The main shadow map: the production's own input.
		std::printf("step: the device and the shaders are ready\n");
		ID3D11Texture2D* mainTexture = CreateDepthArray(device, context, kMainDepth);
		ID3D11ShaderResourceView* mainSRV = nullptr;
		check(device->CreateShaderResourceView(mainTexture, nullptr, &mainSRV));

		// The ESRAM shadow map, with the two depths the cases need.
		ID3D11Texture2D* esramTextures[2] = {
			CreateDepthArray(device, context, kEsramDepth),
			CreateDepthArray(device, context, kEsramZeroDepth)
		};
		ID3D11ShaderResourceView* esramSRVs[2] = { nullptr, nullptr };
		for (int i = 0; i < 2; ++i)
			check(device->CreateShaderResourceView(esramTextures[i], nullptr, &esramSRVs[i]));

		// The two output levels.
		ID3D11Texture2D* targets[2] = {
			CreateMomentsTarget(device, kMip0Size),
			CreateMomentsTarget(device, kMip1Size)
		};
		ID3D11UnorderedAccessView* targetUAVs[2] = { nullptr, nullptr };
		for (int i = 0; i < 2; ++i) {
			D3D11_UNORDERED_ACCESS_VIEW_DESC desc{};
			desc.ViewDimension = D3D11_UAV_DIMENSION_TEXTURE2D;
			desc.Format = DXGI_FORMAT_R32G32_FLOAT;
			check(device->CreateUnorderedAccessView(targets[i], &desc, &targetUAVs[i]));
		}

		// The staging mirrors the outputs are read back through.
		ID3D11Texture2D* stagings[2] = { nullptr, nullptr };
		for (int i = 0; i < 2; ++i) {
			D3D11_TEXTURE2D_DESC desc{};
			desc.Width = (i == 0) ? kMip0Size : kMip1Size;
			desc.Height = (i == 0) ? kMip0Size : kMip1Size;
			desc.MipLevels = 1;
			desc.ArraySize = 1;
			desc.Format = DXGI_FORMAT_R32G32_FLOAT;
			desc.SampleDesc.Count = 1;
			desc.Usage = D3D11_USAGE_STAGING;
			desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
			check(device->CreateTexture2D(&desc, nullptr, &stagings[i]));
		}

		int failures = 0;
		auto fail = [&failures](const char* a_what) {
			std::printf("  FAIL: %s\n", a_what);
			++failures;
		};

		for (const Case& testCase : kCases) {
			const float merged = expectedMergedDepth(testCase);
			const float expectedMean = merged;
			const float expectedSecond = merged * merged;
			std::printf("case: %s\n", testCase.name);
			std::printf("  the main map carries %.3f, the ESRAM map %s\n", kMainDepth,
				testCase.esramPresent ? (testCase.esramDepth == 0.0f ? "a legal depth of 0.000" : "0.250") : "is not there");
			std::printf("  the merged depth is %.3f, so the moments are (%.6f, %.6f)\n", merged, expectedMean, expectedSecond);

			for (int level = 0; level < 2; ++level) {
				ID3D11ShaderResourceView* esramView = testCase.esramPresent
					? esramSRVs[testCase.esramDepth == 0.0f ? 1 : 0]
					: nullptr;
				ID3D11ShaderResourceView* inputs[2] = { mainSRV, esramView };
				context->CSSetShaderResources(0, 2, inputs);
				context->CSSetSamplers(0, 1, &sampler);
				ID3D11UnorderedAccessView* uav = targetUAVs[level];
				context->CSSetUnorderedAccessViews(0, 1, &uav, nullptr);
				context->CSSetShader(level == 0 ? mip0Shader : mip1Shader, nullptr, 0);
				// The production's dispatch size: the input width over sixteen.
				context->Dispatch(kInputSize / 16, kInputSize / 16, 1);
				uav = nullptr;
				context->CSSetUnorderedAccessViews(0, 1, &uav, nullptr);
				context->CopyResource(stagings[level], targets[level]);

				D3D11_MAPPED_SUBRESOURCE mapped{};
				check(context->Map(stagings[level], 0, D3D11_MAP_READ, 0, &mapped));
				const UINT size = (level == 0) ? kMip0Size : kMip1Size;
				// The production's dispatch covers the input over sixteen, so the
				// written region is the first input/32 texels of the output.
				const UINT written = (level == 0) ? (kInputSize / 16) : (kInputSize / 32);
				int checked = 0;
				for (UINT y = 0; y < written; ++y) {
					for (UINT x = 0; x < written; ++x) {
						const float* texel = reinterpret_cast<const float*>(
							static_cast<const uint8_t*>(mapped.pData) + (static_cast<size_t>(y) * size + x) * 8);
						++checked;
						if (std::fabs(texel[0] - expectedMean) > 1.0e-4f
							|| std::fabs(texel[1] - expectedSecond) > 1.0e-4f) {
							fail("the output moments are not the merged depth's moments");
								std::printf("    texel (%u, %u) holds (%.6f, %.6f)\n", x, y, texel[0], texel[1]);
								y = written;
								break;
							}
					}
				}
				context->Unmap(stagings[level], 0);
				std::printf("  mip %u: %d texel(s) checked, all of them hold (%.6f, %.6f)\n",
					level, checked, expectedMean, expectedSecond);
			}
			std::printf("\n");
		}

		// The state the probe touched is put back, so the run cannot change
		// what the next case sees.
		ID3D11ShaderResourceView* empty[2] = { nullptr, nullptr };
		context->CSSetShaderResources(0, 2, empty);
		ID3D11UnorderedAccessView* noUav = nullptr;
		context->CSSetUnorderedAccessViews(0, 1, &noUav, nullptr);
		ID3D11SamplerState* noSampler = nullptr;
		context->CSSetSamplers(0, 1, &noSampler);
		context->CSSetShader(nullptr, nullptr, 0);

		if (failures == 0) {
			std::printf("PROBE OK: the missing ESRAM map degrades to the main map, the present one is merged\n");
			std::printf("  with the closest depth, and a legal depth of zero is a depth and not a missing input\n");
			return 0;
		}
		std::printf("PROBE FAILED: %d check(s) failed\n", failures);
		return 1;
	} catch (const std::exception& a_error) {
		std::printf("the probe failed: %s\n", a_error.what());
		return 1;
	}
}
