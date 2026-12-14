#pragma once

#include "../Buffer.h"
#include "../Utils/D3D11ScopedBindings.h"

#include <DirectXMath.h>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <d3d11.h>
#include <memory>
#include <wrl/client.h>

namespace GPUParticlesDepthCollision
{
	struct DepthPrepareCBData
	{
		float cameraData[4]{};
		float viewportAndScale[4]{};
		uint32_t outputSizeAndSrcSize[4]{};
	};
	static_assert(sizeof(DepthPrepareCBData) == 48);

	struct DepthCollisionCBData
	{
		DirectX::XMFLOAT4X4 prevViewProj{};
		DirectX::XMFLOAT4X4 prevInvViewProj{};
		float prevCameraPos[4]{};  // xyz, w = 1.0f if valid else 0.0f
		float texInfo[4]{};        // x = outW, y = outH, z = 1/outW, w = 1/outH
		float nearFar[4]{};        // x = near, y = far, z = 0, w = 0
	};
	static_assert(sizeof(DepthCollisionCBData) == 176);

	struct State
	{
		Microsoft::WRL::ComPtr<ID3D11ComputeShader> prepareCS;
		bool compileAttempted = false;
		Microsoft::WRL::ComPtr<ID3D11Texture2D> linearDepthTex;
		Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> linearDepthSRV;
		Microsoft::WRL::ComPtr<ID3D11UnorderedAccessView> linearDepthUAV;
		std::unique_ptr<ConstantBuffer> prepareCB;
		std::unique_ptr<ConstantBuffer> simCB;

		uint32_t width = 0;
		uint32_t height = 0;
		uint64_t lastSceneEpoch = 0;
		bool lastThirdPerson = false;
		bool wasPaused = false;
		bool valid = false;
		DepthCollisionCBData cpuCB{};

		void Invalidate() noexcept
		{
			valid = false;
			cpuCB.prevCameraPos[3] = 0.0f;
		}

		void Reset() noexcept
		{
			prepareCS.Reset();
			compileAttempted = false;
			linearDepthUAV.Reset();
			linearDepthSRV.Reset();
			linearDepthTex.Reset();
			prepareCB.reset();
			simCB.reset();
			width = 0;
			height = 0;
			lastSceneEpoch = 0;
			lastThirdPerson = false;
			wasPaused = false;
			valid = false;
			cpuCB = {};
		}

		ID3D11ShaderResourceView* LinearDepthSRV() const noexcept
		{
			return valid ? linearDepthSRV.Get() : nullptr;
		}

		ID3D11Buffer* SimCB() const noexcept
		{
			return simCB ? simCB->CB() : nullptr;
		}

		void UpdateSimCB(bool a_paused) noexcept
		{
			if (a_paused) {
				wasPaused = true;
				Invalidate();
			}
			if (!simCB) {
				if (!globals::d3d::device)
					return;
				try {
					simCB = std::make_unique<ConstantBuffer>(ConstantBufferDesc<DepthCollisionCBData>(), "GPUParticles::DepthCollisionCB");
				} catch (...) {
					simCB.reset();
					return;
				}
			}
			cpuCB.prevCameraPos[3] = valid ? 1.0f : 0.0f;
			simCB->Update(cpuCB);
		}

		void CaptureEndOfDraw(
			ID3D11Device* a_device,
			ID3D11DeviceContext* a_context,
			ID3D11ShaderResourceView* a_sceneDepthSRV,
			const D3D11_VIEWPORT& a_viewport,
			const float4x4& a_cameraView,
			const float4x4& a_cameraProj,
			const float4x4& a_cameraViewProj,
			bool a_terrainViewProj,
			const float3& a_cameraPosAdjust,
			const float4& a_cameraData,
			uint64_t a_sceneEpoch,
			bool a_isThirdPerson,
			bool a_paused) noexcept
		{
			if (!a_device || !a_context || !a_sceneDepthSRV || a_paused ||
				a_viewport.Width < 2.0f || a_viewport.Height < 2.0f ||
				!std::isfinite(a_cameraData.x) || !std::isfinite(a_cameraData.z) || !std::isfinite(a_cameraData.w) ||
				std::abs(a_cameraData.x) < 1e-6f || std::abs(a_cameraData.x - a_cameraData.z) < 1e-6f) {
				Invalidate();
				return;
			}

			if (!compileAttempted) {
				compileAttempted = true;
				prepareCS.Attach(static_cast<ID3D11ComputeShader*>(
					Util::CompileShader(L"Data\\Shaders\\GPUParticles\\DepthCollisionPrepareCS.hlsl", {}, "cs_5_0")));
				if (prepareCS)
					Util::SetResourceName(prepareCS.Get(), "GPUParticles::DepthCollisionPrepareCS");
			}
			if (!prepareCS) {
				Invalidate();
				return;
			}

			const uint32_t outW = std::max(1u, static_cast<uint32_t>(a_viewport.Width * 0.5f));
			const uint32_t outH = std::max(1u, static_cast<uint32_t>(a_viewport.Height * 0.5f));
			const bool dimChanged = (outW != width || outH != height || !linearDepthTex || !linearDepthSRV || !linearDepthUAV);
			if (dimChanged) {
				linearDepthUAV.Reset();
				linearDepthSRV.Reset();
				linearDepthTex.Reset();
				D3D11_TEXTURE2D_DESC td{};
				td.Width = outW;
				td.Height = outH;
				td.MipLevels = 1;
				td.ArraySize = 1;
				td.Format = DXGI_FORMAT_R32_FLOAT;
				td.SampleDesc.Count = 1;
				td.Usage = D3D11_USAGE_DEFAULT;
				td.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
				if (FAILED(a_device->CreateTexture2D(&td, nullptr, &linearDepthTex)) ||
					FAILED(a_device->CreateShaderResourceView(linearDepthTex.Get(), nullptr, &linearDepthSRV)) ||
					FAILED(a_device->CreateUnorderedAccessView(linearDepthTex.Get(), nullptr, &linearDepthUAV))) {
					linearDepthUAV.Reset();
					linearDepthSRV.Reset();
					linearDepthTex.Reset();
					width = height = 0;
					Invalidate();
					return;
				}
				Util::SetResourceName(linearDepthTex.Get(), "GPUParticles::PrevLinearDepth");
				Util::SetResourceName(linearDepthSRV.Get(), "GPUParticles::PrevLinearDepthSRV");
				Util::SetResourceName(linearDepthUAV.Get(), "GPUParticles::PrevLinearDepthUAV");
				width = outW;
				height = outH;
			}

			if (!prepareCB) {
				try {
					prepareCB = std::make_unique<ConstantBuffer>(ConstantBufferDesc<DepthPrepareCBData>(), "GPUParticles::DepthPrepareCB");
				} catch (...) {
					prepareCB.reset();
					Invalidate();
					return;
				}
			}

			Microsoft::WRL::ComPtr<ID3D11Resource> depthRes;
			Microsoft::WRL::ComPtr<ID3D11Texture2D> depthTex;
			a_sceneDepthSRV->GetResource(&depthRes);
			if (!depthRes || FAILED(depthRes.As(&depthTex))) {
				Invalidate();
				return;
			}
			D3D11_TEXTURE2D_DESC srcDesc{};
			depthTex->GetDesc(&srcDesc);
			if (srcDesc.Width == 0 || srcDesc.Height == 0) {
				Invalidate();
				return;
			}

			DirectX::XMFLOAT4X4 view{}, proj{}, viewProj{};
			std::memcpy(&view, &a_cameraView, sizeof(view));
			std::memcpy(&proj, &a_cameraProj, sizeof(proj));
			std::memcpy(&viewProj, &a_cameraViewProj, sizeof(viewProj));
			const auto forward = a_terrainViewProj ? DirectX::XMLoadFloat4x4(&viewProj) :
				DirectX::XMLoadFloat4x4(&proj) * DirectX::XMLoadFloat4x4(&view);
			DirectX::XMVECTOR det{};
			const auto inverse = DirectX::XMMatrixInverse(&det, forward);
			const float detVal = DirectX::XMVectorGetX(det);
			if (!std::isfinite(detVal) || std::abs(detVal) < 1e-12f) {
				Invalidate();
				return;
			}

			DepthPrepareCBData prep{};
			prep.cameraData[0] = a_cameraData.x;
			prep.cameraData[1] = a_cameraData.y;
			prep.cameraData[2] = a_cameraData.z;
			prep.cameraData[3] = a_cameraData.w;
			prep.viewportAndScale[0] = a_viewport.TopLeftX;
			prep.viewportAndScale[1] = a_viewport.TopLeftY;
			prep.viewportAndScale[2] = a_viewport.Width;
			prep.viewportAndScale[3] = a_viewport.Height;
			prep.outputSizeAndSrcSize[0] = outW;
			prep.outputSizeAndSrcSize[1] = outH;
			prep.outputSizeAndSrcSize[2] = srcDesc.Width;
			prep.outputSizeAndSrcSize[3] = srcDesc.Height;
			prepareCB->Update(prep);

			{
				Util::D3D11Bindings::SavedComputeBindings<1, 1, 1> guard(a_context);
				ID3D11Buffer* cb = prepareCB->CB();
				ID3D11ShaderResourceView* srv = a_sceneDepthSRV;
				ID3D11UnorderedAccessView* uav = linearDepthUAV.Get();
				a_context->CSSetShader(prepareCS.Get(), nullptr, 0);
				a_context->CSSetConstantBuffers(0, 1, &cb);
				a_context->CSSetShaderResources(0, 1, &srv);
				a_context->CSSetUnorderedAccessViews(0, 1, &uav, nullptr);
				a_context->Dispatch((outW + 7u) / 8u, (outH + 7u) / 8u, 1u);
				guard.UnbindOutputs(a_context);
				guard.UnbindInputs(a_context);
				guard.Restore(a_context);
			}

			const float dx = a_cameraPosAdjust.x - cpuCB.prevCameraPos[0];
			const float dy = a_cameraPosAdjust.y - cpuCB.prevCameraPos[1];
			const float dz = a_cameraPosAdjust.z - cpuCB.prevCameraPos[2];
			const float camDistSq = dx * dx + dy * dy + dz * dz;
			const bool discontinuity = dimChanged || wasPaused ||
				(a_sceneEpoch != lastSceneEpoch) ||
				(a_isThirdPerson != lastThirdPerson) ||
				(valid && (!std::isfinite(camDistSq) || camDistSq > 512.0f * 512.0f));

			DirectX::XMStoreFloat4x4(&cpuCB.prevViewProj, forward);
			DirectX::XMStoreFloat4x4(&cpuCB.prevInvViewProj, inverse);
			cpuCB.prevCameraPos[0] = a_cameraPosAdjust.x;
			cpuCB.prevCameraPos[1] = a_cameraPosAdjust.y;
			cpuCB.prevCameraPos[2] = a_cameraPosAdjust.z;
			cpuCB.texInfo[0] = static_cast<float>(outW);
			cpuCB.texInfo[1] = static_cast<float>(outH);
			cpuCB.texInfo[2] = 1.0f / static_cast<float>(outW);
			cpuCB.texInfo[3] = 1.0f / static_cast<float>(outH);
			cpuCB.nearFar[0] = a_cameraData.w / a_cameraData.x;
			cpuCB.nearFar[1] = a_cameraData.w / (a_cameraData.x - a_cameraData.z);
			cpuCB.nearFar[2] = 0.0f;
			cpuCB.nearFar[3] = 0.0f;

			lastSceneEpoch = a_sceneEpoch;
			lastThirdPerson = a_isThirdPerson;
			wasPaused = false;
			valid = !discontinuity;
			cpuCB.prevCameraPos[3] = valid ? 1.0f : 0.0f;
		}
	};
}
