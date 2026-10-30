// The host of the production sampler's mip range probe.
//
// WHAT IS UNDER TEST
//
// The particle pass binds ONE sampler for the sprite array and for the
// variance shadow map (GPUParticles::linearClampSampler). The shadow map
// keeps its two cascades in two mip levels, and the production reads them
// with SampleLevel(LinearSampler, uv, 1u - cascadeIndex).
//
// The sampler DESCRIPTION is not written out here: the host includes the very
// header the production includes - CommunityShaders/src/Utils/
// LinearClampSampler.h - and builds the state from it. A sampler whose MaxLOD
// is zero clamps every mip request to mip 0, so the cascade 0 reading would
// take the cascade 1 moments. The probe therefore measures the PRODUCTION's
// sampler, not a copy of it.
//
// THE ORACLE
//
// The two mips hold maximally different moments:
//
//   mip 1 (cascade 0)  (0, 0)  the Chebyshev bound reads it as fully occluded
//   mip 0 (cascade 1)  (1, 1)  the Chebyshev bound reads it as fully lit
//
// so "which mip was read" is answered by the measured number alone: 0 means
// mip 1, 1 means mip 0. The host does not repeat the bound's arithmetic.
//
// The probe is a PIXEL shader, like the production path: the shared header
// declares the directional shadow light data at t98, and a compute shader only
// has thirty two shader resource slots.

#include <d3d11.h>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <stdexcept>
#include <string>
#include <vector>

// The production's own sampler description.
#include "Utils/LinearClampSampler.h"

namespace
{
void check(HRESULT a_result)
{
	if (FAILED(a_result))
		throw std::runtime_error("a D3D call failed");
}

std::vector<char> LoadBlob(const std::string& a_path)
{
	std::ifstream file(a_path, std::ios::binary);
	if (!file)
		throw std::runtime_error("cannot open " + a_path);
	return std::vector<char>((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
}

// The two mips' moments. (0, 0) is fully occluded and (1, 1) is fully lit.
struct Moments
{
	float mean;
	float second;
};

const Moments kMip1 = { 0.0f, 0.0f };  // cascade 0's moments: mip 1
const Moments kMip0 = { 1.0f, 1.0f };  // cascade 1's moments: mip 0

// The point both cascades are sampled at: inside the map's UV, and a depth
// that is behind both moments, so the bound is not short circuited by the
// "depth <= mean" branch.
const float kSampleU = 0.5f;
const float kSampleV = 0.5f;
const float kSampleDepth = 0.75f;
}

int main(int argc, char** argv)
{
	try {
		const std::string binPath = argc > 1 ? argv[1] : "shadow_sampler_probe";

		ID3D11Device* device = nullptr;
		ID3D11DeviceContext* context = nullptr;
		check(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0,
			D3D11_SDK_VERSION, &device, nullptr, &context));

		const std::vector<char> vertexCode = LoadBlob(binPath + ".vs");
		const std::vector<char> pixelCode = LoadBlob(binPath + ".ps");
		ID3D11VertexShader* vertexShader = nullptr;
		ID3D11PixelShader* pixelShader = nullptr;
		check(device->CreateVertexShader(vertexCode.data(), vertexCode.size(), nullptr, &vertexShader));
		check(device->CreatePixelShader(pixelCode.data(), pixelCode.size(), nullptr, &pixelShader));

		// The shadow map: two mips, the production's layout (mip 0 holds cascade
		// 1, mip 1 holds cascade 0), in the production's format.
		ID3D11Texture2D* shadowMap = nullptr;
		ID3D11ShaderResourceView* shadowMapSRV = nullptr;
		{
			D3D11_TEXTURE2D_DESC desc{};
			desc.Width = 4;
			desc.Height = 4;
			desc.MipLevels = 2;
			desc.ArraySize = 1;
			desc.Format = DXGI_FORMAT_R16G16_UNORM;
			desc.SampleDesc.Count = 1;
			desc.Usage = D3D11_USAGE_DEFAULT;
			desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
			check(device->CreateTexture2D(&desc, nullptr, &shadowMap));
			for (UINT mip = 0; mip < 2; ++mip) {
				const Moments moments = (mip == 0) ? kMip0 : kMip1;
				const UINT size = 4u >> mip;
				std::vector<UINT> texels(static_cast<size_t>(size) * size, 0u);
				for (size_t i = 0; i < texels.size(); ++i) {
					texels[i] = (static_cast<UINT>(moments.mean * 65535.0f) & 0xFFFFu)
						| ((static_cast<UINT>(moments.second * 65535.0f) & 0xFFFFu) << 16);
				}
				context->UpdateSubresource(shadowMap, mip, nullptr, texels.data(),
					static_cast<UINT>(size * 4), 0);
			}
			check(device->CreateShaderResourceView(shadowMap, nullptr, &shadowMapSRV));
		}

		// THE PRODUCTION'S SAMPLER. The description comes from the very header
		// the production includes.
		ID3D11SamplerState* sampler = nullptr;
		{
			const D3D11_SAMPLER_DESC desc = Util::MakeLinearClampSamplerDesc();
			std::printf("the production's sampler: MinLOD=%g MaxLOD=%g filter=0x%x\n",
				static_cast<double>(desc.MinLOD), static_cast<double>(desc.MaxLOD),
				static_cast<unsigned>(desc.Filter));
			check(device->CreateSamplerState(&desc, &sampler));
		}

		// The probe's own constant block.
		ID3D11Buffer* probeBuffer = nullptr;
		{
			D3D11_BUFFER_DESC desc{};
			desc.ByteWidth = 16;
			desc.Usage = D3D11_USAGE_DYNAMIC;
			desc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
			desc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
			check(device->CreateBuffer(&desc, nullptr, &probeBuffer));
			const float values[4] = { kSampleU, kSampleV, kSampleDepth, 0.0f };
			D3D11_MAPPED_SUBRESOURCE mapped{};
			check(context->Map(probeBuffer, 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped));
			std::memcpy(mapped.pData, values, sizeof(values));
			context->Unmap(probeBuffer, 0);
		}

		// The one pixel target.
		ID3D11Texture2D* target = nullptr;
		ID3D11RenderTargetView* targetRTV = nullptr;
		ID3D11Texture2D* targetStaging = nullptr;
		{
			D3D11_TEXTURE2D_DESC desc{};
			desc.Width = 1;
			desc.Height = 1;
			desc.MipLevels = 1;
			desc.ArraySize = 1;
			desc.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
			desc.SampleDesc.Count = 1;
			desc.Usage = D3D11_USAGE_DEFAULT;
			desc.BindFlags = D3D11_BIND_RENDER_TARGET;
			check(device->CreateTexture2D(&desc, nullptr, &target));
			check(device->CreateRenderTargetView(target, nullptr, &targetRTV));

			D3D11_TEXTURE2D_DESC stagingDesc = desc;
			stagingDesc.Usage = D3D11_USAGE_STAGING;
			stagingDesc.BindFlags = 0;
			stagingDesc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
			check(device->CreateTexture2D(&stagingDesc, nullptr, &targetStaging));
		}

		ID3D11RasterizerState* rasterizer = nullptr;
		{
			D3D11_RASTERIZER_DESC desc{};
			desc.FillMode = D3D11_FILL_SOLID;
			desc.CullMode = D3D11_CULL_NONE;
			desc.DepthClipEnable = TRUE;
			check(device->CreateRasterizerState(&desc, &rasterizer));
		}
		ID3D11DepthStencilState* depthStencil = nullptr;
		{
			D3D11_DEPTH_STENCIL_DESC desc{};
			desc.DepthEnable = FALSE;
			desc.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO;
			check(device->CreateDepthStencilState(&desc, &depthStencil));
		}

		ID3D11RenderTargetView* targets[] = { targetRTV };
		context->OMSetRenderTargets(1, targets, nullptr);
		context->OMSetDepthStencilState(depthStencil, 0);
		context->RSSetState(rasterizer);
		context->IASetInputLayout(nullptr);
		context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
		D3D11_VIEWPORT viewport{};
		viewport.Width = 1.0f;
		viewport.Height = 1.0f;
		viewport.MaxDepth = 1.0f;
		context->RSSetViewports(1, &viewport);
		context->VSSetShader(vertexShader, nullptr, 0);
		context->PSSetShader(pixelShader, nullptr, 0);
		context->PSSetConstantBuffers(0, 1, &probeBuffer);
		context->PSSetShaderResources(18, 1, &shadowMapSRV);
		context->PSSetSamplers(0, 1, &sampler);
		const float clear[4] = { -1.0f, -2.0f, -3.0f, -4.0f };
		context->ClearRenderTargetView(targetRTV, clear);
		context->Draw(3, 0);

		context->CopyResource(targetStaging, target);
		D3D11_MAPPED_SUBRESOURCE mapped{};
		check(context->Map(targetStaging, 0, D3D11_MAP_READ, 0, &mapped));
		float measured[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
		std::memcpy(measured, mapped.pData, sizeof(measured));
		context->Unmap(targetStaging, 0);

		const float cascade0 = measured[0];
		const float cascade1 = measured[1];
		std::printf("the sample is at (%.3f, %.3f, %.3f)\n", kSampleU, kSampleV, kSampleDepth);
		std::printf("mip 0 (cascade 1) holds the moments (%.1f, %.1f); mip 1 (cascade 0) holds (%.1f, %.1f)\n",
			kMip0.mean, kMip0.second, kMip1.mean, kMip1.second);
		std::printf("cascade 0 read %.7f (0 = mip 1, 1 = mip 0)\n", cascade0);
		std::printf("cascade 1 read %.7f (0 = mip 1, 1 = mip 0)\n", cascade1);

		int failures = 0;
		auto fail = [&failures](const char* a_what) {
			std::printf("  FAIL: %s\n", a_what);
			++failures;
		};

		// Cascade 0 must have read MIP 1, and cascade 1 MIP 0. The two answers
		// are 0 and 1, so there is nothing in between to be ambiguous about.
		if (!(cascade0 < 1.0e-3f))
			fail("cascade 0 did not read mip 1: the sampler's mip range clamps the request to mip 0");
		if (!(cascade1 > 1.0f - 1.0e-3f))
			fail("cascade 1 did not read mip 0");

		// The two readings must not be the same reading: a probe that read one
		// mip for both cascades would pass the first check only by accident.
		if (std::fabs(cascade0 - cascade1) < 0.5f)
			fail("both cascades read the same mip");

		if (failures == 0) {
			std::printf("PROBE OK: the production sampler reaches mip 1, so cascade 0 reads its own moments\n");
			return 0;
		}
		std::printf("PROBE FAILED: %d check(s) failed\n", failures);
		return 1;
	} catch (const std::exception& a_error) {
		std::printf("the probe failed: %s\n", a_error.what());
		return 1;
	}
}
