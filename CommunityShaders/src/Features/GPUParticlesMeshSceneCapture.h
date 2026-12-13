#pragma once

#include "GPUParticlesMeshEmission.h"
#include "ShaderCache.h"
#include "State.h"
#include "Utils/Game.h"

#include <DirectXMath.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <d3d11.h>
#include <memory>
#include <string>
#include <vector>

namespace GPUParticlesMeshSceneCapture
{
	static constexpr uint32_t kMaxSceneTargets = 8u;

	enum class TargetState : uint8_t
	{
		ColdFallback = 0,
		Live = 1,
		OffscreenCached = 2
	};

	struct DrawKey
	{
		const RE::BSGeometry* geom = nullptr;
		UINT start = 0;
		INT base = 0;
		UINT count = 0;

		bool operator==(const DrawKey&) const = default;
	};

	struct Target
	{
		const RE::NiAVObject* matchRoot = nullptr;
		const RE::NiAVObject* firstPersonMatchRoot = nullptr;
		const RE::NiAVObject* transformNode = nullptr;
		RE::ObjectRefHandle owner{};
		const RE::NiAVObject* expectedOwnerRoot = nullptr;
		bool rootFallback = false;
		uint32_t maxTriangles = GPUParticlesMeshEmission::kMaxTriangles;

		std::shared_ptr<GPUParticlesMeshEmission::Surface> surface;
		DirectX::XMFLOAT4X4 capturedRoot{};
		DirectX::XMFLOAT4X4 deltaTransform{};
		bool hasCachedCapture = false;
		bool cachedStatic = false;
		uint32_t cachedTris = 0;
		uint32_t lastSubmeshes = 0;
		TargetState state = TargetState::ColdFallback;
		std::vector<DrawKey> cachedDrawKeys;

		// Accumulated during Main_RenderWorld / Main_RenderFirstPersonView and finalized in PrepareAndRunDynamicBatchedUpdate.
		uint32_t frameCapturedTris = 0;
		uint32_t frameSubmeshCount = 0;
		bool frameHasSkinned = false;
		bool frameInFirstPerson = false;
		bool frameAppendedStatic = false;
		bool pendingStaticRecapture = false;
		std::vector<DrawKey> frameDrawKeys;
		std::vector<DrawKey> frameSeenStaticKeys;
		DirectX::XMFLOAT4X4 frameRootSnapshot{};
		bool frameRootValid = false;
	};

	inline bool MatricesNearlyEqual(const DirectX::XMFLOAT4X4& a, const DirectX::XMFLOAT4X4& b, float eps = 1e-3f)
	{
		const float* fa = &a._11;
		const float* fb = &b._11;
		for (int i = 0; i < 16; ++i) {
			if (std::abs(fa[i] - fb[i]) > eps)
				return false;
		}
		return true;
	}

	inline bool HasGeometryInSubtree(RE::NiAVObject* a_root)
	{
		if (!a_root)
			return false;
		std::vector<RE::NiAVObject*> stack;
		stack.push_back(a_root);
		uint32_t visited = 0u;
		while (!stack.empty() && visited < 256u) {
			auto* cur = stack.back();
			stack.pop_back();
			if (!cur)
				continue;
			++visited;
			if (cur->AsGeometry())
				return true;
			if (auto* node = cur->AsNode()) {
				for (const auto& child : node->GetChildren()) {
					if (child)
						stack.push_back(child.get());
				}
			}
		}
		return false;
	}

	inline bool ReadNiWorldMatrix(const RE::NiAVObject* a_node, DirectX::XMFLOAT4X4& a_out)
	{
		if (!a_node)
			return false;
		const auto& w = a_node->world;
		const float s = w.scale;
		if (!std::isfinite(s) || std::abs(s) <= 1e-6f)
			return false;
		const auto& r = w.rotate.entry;
		const auto& t = w.translate;
		const float vals[12]{
			r[0][0] * s, r[0][1] * s, r[0][2] * s, t.x,
			r[1][0] * s, r[1][1] * s, r[1][2] * s, t.y,
			r[2][0] * s, r[2][1] * s, r[2][2] * s, t.z
		};
		for (float v : vals) {
			if (!std::isfinite(v))
				return false;
		}
		a_out = DirectX::XMFLOAT4X4{
			vals[0], vals[1], vals[2], vals[3],
			vals[4], vals[5], vals[6], vals[7],
			vals[8], vals[9], vals[10], vals[11],
			0.0f,    0.0f,    0.0f,     1.0f
		};
		return true;
	}

	inline bool ComputeDeltaTransform(const DirectX::XMFLOAT4X4& a_current, const DirectX::XMFLOAT4X4& a_captured, DirectX::XMFLOAT4X4& a_out)
	{
		const DirectX::XMMATRIX cur = DirectX::XMLoadFloat4x4(&a_current);
		const DirectX::XMMATRIX cap = DirectX::XMLoadFloat4x4(&a_captured);
		DirectX::XMVECTOR det{};
		const DirectX::XMMATRIX invCap = DirectX::XMMatrixInverse(&det, cap);
		if (std::abs(DirectX::XMVectorGetX(det)) <= 1e-12f)
			return false;
		// Both matrices use column-vector convention in row-major storage (mul(M, v)),
		// so current * inv(captured) is standard XMMatrixMultiply(cur, invCap).
		const DirectX::XMMATRIX delta = DirectX::XMMatrixMultiply(cur, invCap);
		DirectX::XMStoreFloat4x4(&a_out, delta);
		const float* f = &a_out._11;
		for (int i = 0; i < 16; ++i) {
			if (!std::isfinite(f[i]))
				return false;
		}
		return true;
	}

	class Manager
	{
	public:
		bool HasActiveTargets() const { return active.load(std::memory_order_relaxed); }

		void BeginWindow(bool a_firstPerson)
		{
			++windowDepth;
			if (a_firstPerson) {
				inFirstPerson = true;
			} else if (RE::NiCamera* worldCam = RE::Main::WorldRootCamera()) {
				const auto& pos = worldCam->world.translate;
				if (std::isfinite(pos.x) && std::isfinite(pos.y) && std::isfinite(pos.z)) {
					worldEyeSnapshot = pos;
					worldEyeValid = true;
				}
			}
		}

		void EndWindow()
		{
			if (windowDepth > 0u)
				--windowDepth;
			if (windowDepth == 0u)
				inFirstPerson = false;
			pending = {};
		}

		template <class EmitterList>
		void SyncTargets(const EmitterList& a_emitters, bool a_followPlayer)
		{
			if (REL::Module::IsVR()) {
				targets.clear();
				emitterToTarget.assign(a_emitters.size(), -1);
				active.store(false, std::memory_order_relaxed);
				return;
			}

			emitterToTarget.assign(a_emitters.size(), -1);
			std::vector<Target> nextTargets;
			nextTargets.reserve(kMaxSceneTargets);

			auto* player = RE::PlayerCharacter::GetSingleton();
			RE::NiAVObject* playerRoot3P = player ? player->Get3D(false) : nullptr;
			RE::NiAVObject* playerRoot1P = player ? player->Get3D(true) : nullptr;

			for (size_t i = 0; i < a_emitters.size(); ++i) {
				const auto& e = a_emitters[i];
				if (static_cast<uint32_t>(e.shape.type) != 5u || static_cast<uint32_t>(e.shape.meshSource) != 1u || e.quota == 0u)
					continue;

				const RE::NiAVObject* matchRoot = nullptr;
				const RE::NiAVObject* fpMatchRoot = nullptr;
				const RE::NiAVObject* transformNode = nullptr;
				RE::ObjectRefHandle owner{};
				const RE::NiAVObject* expectedOwnerRoot = nullptr;
				bool rootFallback = false;

				if (e.attachNode) {
					transformNode = e.attachNode.get();
					owner = e.attachOwner;
					expectedOwnerRoot = e.attachRootIdentity;
					if (HasGeometryInSubtree(e.attachNode.get())) {
						matchRoot = e.attachNode.get();
					} else if (e.attachRootIdentity) {
						matchRoot = e.attachRootIdentity;
						rootFallback = true;
					} else if (auto ownerRef = e.attachOwner.get(); ownerRef && ownerRef->Get3D(false)) {
						matchRoot = ownerRef->Get3D(false);
						expectedOwnerRoot = matchRoot;
						rootFallback = true;
					}
					if (player && owner == player->GetHandle()) {
						if (playerRoot1P)
							fpMatchRoot = playerRoot1P;
						if (playerRoot3P && (matchRoot == playerRoot1P || rootFallback)) {
							matchRoot = playerRoot3P;
							transformNode = playerRoot3P;
						}
					}
				} else if (a_followPlayer && player && playerRoot3P) {
					owner = player->GetHandle();
					expectedOwnerRoot = playerRoot3P;
					matchRoot = playerRoot3P;
					fpMatchRoot = playerRoot1P;
					transformNode = playerRoot3P;
				}

				if (!matchRoot || !transformNode)
					continue;

				// Validate owner handle & root identity before reusing any cache.
				bool ownerValid = true;
				if (owner) {
					auto ownerRef = owner.get();
					if (!ownerRef) {
						ownerValid = false;
					} else if (expectedOwnerRoot &&
					           ownerRef->Get3D() != expectedOwnerRoot &&
					           ownerRef->Get3D(false) != expectedOwnerRoot &&
					           ownerRef->Get3D(true) != expectedOwnerRoot) {
						ownerValid = false;
					}
				}
				if (!ownerValid)
					continue;

				const uint32_t maxTris = std::clamp(e.shape.meshMaxTriangles, 1u, GPUParticlesMeshEmission::kMaxTriangles);

				int32_t foundNext = -1;
				for (size_t t = 0; t < nextTargets.size(); ++t) {
					if (nextTargets[t].matchRoot == matchRoot && nextTargets[t].maxTriangles == maxTris) {
						foundNext = static_cast<int32_t>(t);
						break;
					}
				}
				if (foundNext >= 0) {
					emitterToTarget[i] = foundNext;
					continue;
				}

				if (nextTargets.size() >= kMaxSceneTargets) {
					if (!targetCapWarned) {
						targetCapWarned = true;
						logger::warn("[GPU Particles] Scene mesh emission target pool full (max {}); remaining emitters stay on ColdFallback", kMaxSceneTargets);
					}
					continue;
				}

				Target entry{};
				entry.matchRoot = matchRoot;
				entry.firstPersonMatchRoot = fpMatchRoot;
				entry.transformNode = transformNode;
				entry.owner = owner;
				entry.expectedOwnerRoot = expectedOwnerRoot;
				entry.rootFallback = rootFallback;
				entry.maxTriangles = maxTris;
				DirectX::XMStoreFloat4x4(&entry.capturedRoot, DirectX::XMMatrixIdentity());
				DirectX::XMStoreFloat4x4(&entry.deltaTransform, DirectX::XMMatrixIdentity());

				for (auto& old : targets) {
					if (old.matchRoot == matchRoot && old.maxTriangles == maxTris && old.expectedOwnerRoot == expectedOwnerRoot) {
						entry.surface = std::move(old.surface);
						entry.capturedRoot = old.capturedRoot;
						entry.deltaTransform = old.deltaTransform;
						entry.hasCachedCapture = old.hasCachedCapture;
						entry.cachedStatic = old.cachedStatic;
						entry.cachedTris = old.cachedTris;
						entry.lastSubmeshes = old.lastSubmeshes;
						entry.state = old.state;
						entry.cachedDrawKeys = std::move(old.cachedDrawKeys);
						entry.frameCapturedTris = old.frameCapturedTris;
						entry.frameSubmeshCount = old.frameSubmeshCount;
						entry.frameHasSkinned = old.frameHasSkinned;
						entry.frameAppendedStatic = old.frameAppendedStatic;
						entry.pendingStaticRecapture = old.pendingStaticRecapture;
						entry.frameDrawKeys = std::move(old.frameDrawKeys);
						entry.frameSeenStaticKeys = std::move(old.frameSeenStaticKeys);
						entry.frameRootSnapshot = old.frameRootSnapshot;
						entry.frameRootValid = old.frameRootValid;
						break;
					}
				}

				emitterToTarget[i] = static_cast<int32_t>(nextTargets.size());
				nextTargets.push_back(std::move(entry));
			}

			targets = std::move(nextTargets);
			active.store(!targets.empty(), std::memory_order_relaxed);
		}

		void OnSetupGeometry(const RE::BSShader* a_shader, RE::BSRenderPass* a_pass)
		{
			pending = {};
			if (!active.load(std::memory_order_relaxed) || windowDepth == 0u || !a_pass || !a_pass->geometry || !globals::state)
				return;
			if ((globals::state->permutationData.ExtraShaderDescriptor & static_cast<uint32_t>(State::ExtraShaderDescriptors::IsReflections)) != 0u)
				return;
			auto* triShape = a_pass->geometry->AsTriShape();
			if (!triShape)
				return;

			uint32_t matchCount = 0u;
			std::array<uint32_t, 4> matched{};
			const RE::NiAVObject* cur = a_pass->geometry;
			for (uint32_t hop = 0u; cur && hop < 32u && matchCount < 4u; ++hop, cur = cur->parent) {
				for (uint32_t t = 0u; t < static_cast<uint32_t>(targets.size()); ++t) {
					const auto& target = targets[t];
					const bool hit = (cur == target.matchRoot) || (inFirstPerson && target.firstPersonMatchRoot && cur == target.firstPersonMatchRoot);
					if (hit) {
						bool dup = false;
						for (uint32_t k = 0u; k < matchCount; ++k) {
							if (matched[k] == t) {
								dup = true;
								break;
							}
						}
						if (!dup && matchCount < 4u)
							matched[matchCount++] = t;
					}
				}
			}

			if (matchCount == 0u)
				return;

			const auto& geomData = triShape->GetGeometryRuntimeData();
			const bool hasSkinFlag = geomData.vertexDesc.HasFlag(RE::BSGraphics::Vertex::Flags::VF_SKINNED) ||
			                         (a_pass->shaderProperty && a_pass->shaderProperty->flags.any(RE::BSShaderProperty::EShaderPropertyFlag::kSkinned));
			pending.shader = a_shader;
			pending.geometry = a_pass->geometry;
			pending.frame = globals::state->frameCount;
			pending.skinned = (geomData.skinInstance != nullptr) && hasSkinFlag;
			pending.targetCount = matchCount;
			pending.targets = matched;
		}

		void ClearPending() { pending = {}; }

		void OnDrawIndexed(
			ID3D11DeviceContext* a_context,
			GPUParticlesMeshEmission::Runtime& a_runtime,
			void (*a_origDraw)(ID3D11DeviceContext*, UINT, UINT, INT),
			UINT a_count,
			UINT a_start,
			INT a_base)
		{
			if (!active.load(std::memory_order_relaxed) || pending.targetCount == 0u || windowDepth == 0u || a_count < 3u ||
				!a_context || !globals::d3d::device || !globals::state || !a_origDraw)
				return;
			if (globals::state->frameCount != pending.frame || globals::state->currentShader != pending.shader)
				return;

			D3D11_PRIMITIVE_TOPOLOGY topo = D3D11_PRIMITIVE_TOPOLOGY_UNDEFINED;
			a_context->IAGetPrimitiveTopology(&topo);
			if (topo != D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST)
				return;

			const uint32_t vsDesc = globals::state->currentVertexDescriptor;
			const bool descSkinned = (vsDesc & static_cast<uint32_t>(SIE::ShaderCache::LightingShaderFlags::Skinned)) != 0u;
			const bool descVC = (vsDesc & static_cast<uint32_t>(SIE::ShaderCache::LightingShaderFlags::VC)) != 0u;
			const bool descMSN = (vsDesc & static_cast<uint32_t>(SIE::ShaderCache::LightingShaderFlags::ModelSpaceNormals)) != 0u;
			const bool useSkinned = descSkinned || pending.skinned;

			// Verify required engine constant buffers are bound (b12 always; b2 for static, b10 for skinned).
			ID3D11Buffer* b12 = nullptr;
			a_context->VSGetConstantBuffers(12, 1, &b12);
			if (!b12)
				return;
			b12->Release();

			const UINT geomSlot = useSkinned ? 10u : 2u;
			ID3D11Buffer* bGeom = nullptr;
			a_context->VSGetConstantBuffers(geomSlot, 1, &bGeom);
			if (!bGeom)
				return;
			bGeom->Release();

			// Refuse to hijack an already-active SO target.
			ID3D11Buffer* existingSO[4]{};
			a_context->SOGetTargets(4, existingSO);
			bool soBusy = false;
			for (auto* buf : existingSO) {
				if (buf) {
					soBusy = true;
					buf->Release();
				}
			}
			if (soBusy)
				return;

			const DrawKey key{ pending.geometry, a_start, a_base, a_count };
			struct ReadyEntry
			{
				uint32_t targetIdx = 0;
				bool appendStatic = false;
			};
			uint32_t readyCount = 0u;
			std::array<ReadyEntry, 4> readyTargets{};
			for (uint32_t i = 0u; i < pending.targetCount; ++i) {
				const uint32_t ti = pending.targets[i];
				if (ti >= targets.size())
					continue;
				auto& target = targets[ti];
				if (target.cachedStatic && target.hasCachedCapture && target.cachedTris > 0u && target.surface) {
					if (!useSkinned) {
						if (std::find(target.cachedDrawKeys.begin(), target.cachedDrawKeys.end(), key) != target.cachedDrawKeys.end()) {
							if (std::find(target.frameSeenStaticKeys.begin(), target.frameSeenStaticKeys.end(), key) == target.frameSeenStaticKeys.end())
								target.frameSeenStaticKeys.push_back(key);
							continue;
						}
						if (target.cachedTris >= target.maxTriangles)
							continue;
						DirectX::XMFLOAT4X4 nowRoot{};
						const bool samePose = ReadNiWorldMatrix(target.transformNode, nowRoot) && MatricesNearlyEqual(nowRoot, target.capturedRoot);
						if (samePose) {
							readyTargets[readyCount++] = ReadyEntry{ ti, true };
							continue;
						}
						target.pendingStaticRecapture = true;
						continue;
					}
					target.frameHasSkinned = true;
					target.pendingStaticRecapture = true;
					continue;
				}
				if (useSkinned)
					target.frameHasSkinned = true;
				if (target.frameCapturedTris >= target.maxTriangles)
					continue;
				if (std::find(target.frameDrawKeys.begin(), target.frameDrawKeys.end(), key) != target.frameDrawKeys.end())
					continue;
				if (!target.surface)
					target.surface = a_runtime.CreateSceneSurface(globals::d3d::device, target.maxTriangles);
				if (target.surface && target.surface->verticesBuf)
					readyTargets[readyCount++] = ReadyEntry{ ti, false };
			}
			if (readyCount == 0u)
				return;

			if (!a_runtime.EnsureCaptureShaders(globals::d3d::device))
				return;
			const uint32_t variant = GPUParticlesMeshEmission::Runtime::CaptureVariantIndex(useSkinned, descMSN, descVC);
			auto* captureVS = a_runtime.CaptureVS(variant);
			auto* captureSO = a_runtime.CaptureSO(variant);
			if (!captureVS || !captureSO)
				return;

			struct ScopedStreamOutCapture
			{
				ID3D11DeviceContext* ctx;
				ID3D11VertexShader* vs = nullptr;
				ID3D11Buffer* vsCB5 = nullptr;
				ID3D11ClassInstance* vsInst[256]{};
				UINT vsInstCount = 256;
				ID3D11GeometryShader* gs = nullptr;
				ID3D11ClassInstance* gsInst[256]{};
				UINT gsInstCount = 256;
				ID3D11HullShader* hs = nullptr;
				ID3D11ClassInstance* hsInst[256]{};
				UINT hsInstCount = 256;
				ID3D11DomainShader* ds = nullptr;
				ID3D11ClassInstance* dsInst[256]{};
				UINT dsInstCount = 256;
				ID3D11PixelShader* ps = nullptr;
				ID3D11ClassInstance* psInst[256]{};
				UINT psInstCount = 256;
				ID3D11RenderTargetView* rtvs[8]{};
				ID3D11DepthStencilView* dsv = nullptr;
				ID3D11DepthStencilState* dss = nullptr;
				UINT stencilRef = 0;

				explicit ScopedStreamOutCapture(ID3D11DeviceContext* c) : ctx(c)
				{
					ctx->VSGetShader(&vs, vsInst, &vsInstCount);
					ctx->VSGetConstantBuffers(5, 1, &vsCB5);
					ctx->GSGetShader(&gs, gsInst, &gsInstCount);
					ctx->HSGetShader(&hs, hsInst, &hsInstCount);
					ctx->DSGetShader(&ds, dsInst, &dsInstCount);
					ctx->PSGetShader(&ps, psInst, &psInstCount);
					ctx->OMGetRenderTargets(8, rtvs, &dsv);
					ctx->OMGetDepthStencilState(&dss, &stencilRef);
				}

				~ScopedStreamOutCapture()
				{
					ctx->SOSetTargets(0, nullptr, nullptr);
					ctx->OMSetRenderTargets(8, rtvs, dsv);
					ctx->OMSetDepthStencilState(dss, stencilRef);
					ctx->VSSetShader(vs, vsInst, vsInstCount);
					ctx->VSSetConstantBuffers(5, 1, &vsCB5);
					ctx->GSSetShader(gs, gsInst, gsInstCount);
					ctx->HSSetShader(hs, hsInst, hsInstCount);
					ctx->DSSetShader(ds, dsInst, dsInstCount);
					ctx->PSSetShader(ps, psInst, psInstCount);
					if (vs) vs->Release();
					if (vsCB5) vsCB5->Release();
					if (gs) gs->Release();
					if (hs) hs->Release();
					if (ds) ds->Release();
					if (ps) ps->Release();
					for (auto* r : rtvs) if (r) r->Release();
					if (dsv) dsv->Release();
					if (dss) dss->Release();
					for (UINT i = 0; i < vsInstCount; ++i) if (vsInst[i]) vsInst[i]->Release();
					for (UINT i = 0; i < gsInstCount; ++i) if (gsInst[i]) gsInst[i]->Release();
					for (UINT i = 0; i < hsInstCount; ++i) if (hsInst[i]) hsInst[i]->Release();
					for (UINT i = 0; i < dsInstCount; ++i) if (dsInst[i]) dsInst[i]->Release();
					for (UINT i = 0; i < psInstCount; ++i) if (psInst[i]) psInst[i]->Release();
				}
			} restore(a_context);

			DirectX::XMFLOAT4 captureOrigin{ 0.0f, 0.0f, 0.0f, 0.0f };
			if (inFirstPerson) {
				RE::NiPoint3 eye{};
				bool haveEye = false;
				if (RE::NiCamera* worldCam = RE::Main::WorldRootCamera()) {
					const auto& pos = worldCam->world.translate;
					if (std::isfinite(pos.x) && std::isfinite(pos.y) && std::isfinite(pos.z)) {
						eye = pos;
						haveEye = true;
					}
				}
				if (!haveEye && worldEyeValid) {
					eye = worldEyeSnapshot;
					haveEye = true;
				}
				if (!haveEye) {
					const auto& cachedEye = globals::game::frameBufferCached.GetCameraPosAdjust();
					if (std::isfinite(cachedEye.x) && std::isfinite(cachedEye.y) && std::isfinite(cachedEye.z)) {
						eye = { cachedEye.x, cachedEye.y, cachedEye.z };
						haveEye = true;
					}
				}
				if (haveEye) {
					captureOrigin = DirectX::XMFLOAT4{ eye.x, eye.y, eye.z, 1.0f };
					if (!loggedFirstPersonOrigin) {
						loggedFirstPersonOrigin = true;
						logger::debug("[GPU Particles] 1P capture world eye = ({:.2f}, {:.2f}, {:.2f})", eye.x, eye.y, eye.z);
					}
				}
			}
			ID3D11Buffer* originCB = a_runtime.UpdateCaptureOriginCB(globals::d3d::device, a_context, captureOrigin);
			a_context->VSSetConstantBuffers(5, 1, &originCB);

			a_context->OMSetRenderTargets(0, nullptr, nullptr);
			a_context->PSSetShader(nullptr, nullptr, 0);
			a_context->HSSetShader(nullptr, nullptr, 0);
			a_context->DSSetShader(nullptr, nullptr, 0);
			a_context->VSSetShader(captureVS, nullptr, 0);
			a_context->GSSetShader(captureSO, nullptr, 0);

			const UINT subTris = a_count / 3u;
			for (uint32_t i = 0u; i < readyCount; ++i) {
				const auto& entry = readyTargets[i];
				auto& target = targets[entry.targetIdx];
				ID3D11Buffer* soBuf = target.surface->verticesBuf.get();
				if (entry.appendStatic) {
					const UINT offset = target.cachedTris * 36u;
					a_context->SOSetTargets(1, &soBuf, &offset);
					a_origDraw(a_context, a_count, a_start, a_base);
					a_context->SOSetTargets(0, nullptr, nullptr);

					target.cachedDrawKeys.push_back(key);
					if (std::find(target.frameSeenStaticKeys.begin(), target.frameSeenStaticKeys.end(), key) == target.frameSeenStaticKeys.end())
						target.frameSeenStaticKeys.push_back(key);
					target.cachedTris = std::min(target.cachedTris + subTris, target.maxTriangles);
					target.frameAppendedStatic = true;
				} else {
					const UINT offset = (target.frameCapturedTris == 0u) ? 0u : 0xFFFFFFFFu;
					a_context->SOSetTargets(1, &soBuf, &offset);
					a_origDraw(a_context, a_count, a_start, a_base);
					a_context->SOSetTargets(0, nullptr, nullptr);

					target.frameDrawKeys.push_back(key);
					++target.frameSubmeshCount;
					if (inFirstPerson)
						target.frameInFirstPerson = true;
					target.frameCapturedTris = std::min(target.frameCapturedTris + subTris, target.maxTriangles);
					if (!target.frameRootValid)
						target.frameRootValid = ReadNiWorldMatrix(target.transformNode, target.frameRootSnapshot);
				}
			}
		}

		void FinalizeForEmit(ID3D11Device* a_device, ID3D11DeviceContext* a_context, GPUParticlesMeshEmission::Runtime& a_runtime)
		{
			for (auto& target : targets) {
				DirectX::XMFLOAT4X4 currentRoot{};
				bool valid = ReadNiWorldMatrix(target.transformNode, currentRoot);
				if (valid && target.owner) {
					auto ownerRef = target.owner.get();
					if (!ownerRef ||
						(target.expectedOwnerRoot &&
							ownerRef->Get3D() != target.expectedOwnerRoot &&
							ownerRef->Get3D(false) != target.expectedOwnerRoot &&
							ownerRef->Get3D(true) != target.expectedOwnerRoot))
						valid = false;
				}
				if (!valid) {
					target.hasCachedCapture = false;
					target.cachedStatic = false;
					target.cachedTris = 0u;
					target.cachedDrawKeys.clear();
					target.frameCapturedTris = 0u;
					target.frameSubmeshCount = 0u;
					target.frameHasSkinned = false;
					target.frameInFirstPerson = false;
					target.frameAppendedStatic = false;
					target.pendingStaticRecapture = false;
					target.frameDrawKeys.clear();
					target.frameSeenStaticKeys.clear();
					target.frameRootValid = false;
					target.state = TargetState::ColdFallback;
					continue;
				}

				if (target.surface)
					a_runtime.PollTotalArea(a_context, *target.surface);

				if (target.frameCapturedTris > 0u && target.surface) {
					target.surface->triangleCount = target.frameCapturedTris;
					if (a_runtime.ComputeAreaCdf(a_device, a_context, *target.surface)) {
						target.hasCachedCapture = true;
						target.cachedStatic = !target.frameHasSkinned && !target.frameInFirstPerson;
						if (target.cachedStatic)
							target.cachedDrawKeys = target.frameDrawKeys;
						else
							target.cachedDrawKeys.clear();
						target.cachedTris = target.frameCapturedTris;
						target.lastSubmeshes = target.frameSubmeshCount;
						target.capturedRoot = target.frameRootValid ? target.frameRootSnapshot : currentRoot;
						if (!ComputeDeltaTransform(currentRoot, target.capturedRoot, target.deltaTransform))
							DirectX::XMStoreFloat4x4(&target.deltaTransform, DirectX::XMMatrixIdentity());
						target.state = TargetState::Live;
					} else {
						target.cachedStatic = false;
						target.cachedDrawKeys.clear();
						target.state = TargetState::ColdFallback;
					}
					target.pendingStaticRecapture = false;
				} else if (target.frameAppendedStatic && target.hasCachedCapture && target.cachedTris > 0u && target.surface) {
					target.surface->triangleCount = target.cachedTris;
					if (a_runtime.ComputeAreaCdf(a_device, a_context, *target.surface)) {
						target.lastSubmeshes = static_cast<uint32_t>(target.cachedDrawKeys.size());
						if (!ComputeDeltaTransform(currentRoot, target.capturedRoot, target.deltaTransform))
							DirectX::XMStoreFloat4x4(&target.deltaTransform, DirectX::XMMatrixIdentity());
						target.state = TargetState::Live;
					} else {
						target.cachedStatic = false;
						target.cachedDrawKeys.clear();
						target.state = TargetState::ColdFallback;
					}
				} else if (target.hasCachedCapture && target.cachedTris > 0u && target.surface) {
					target.surface->triangleCount = target.cachedTris;
					const bool reusedStatic = target.cachedStatic && !target.frameSeenStaticKeys.empty();
					if (target.pendingStaticRecapture) {
						target.cachedStatic = false;
						target.cachedDrawKeys.clear();
						target.pendingStaticRecapture = false;
					}
					if (ComputeDeltaTransform(currentRoot, target.capturedRoot, target.deltaTransform)) {
						target.state = reusedStatic ? TargetState::Live : TargetState::OffscreenCached;
					} else {
						target.hasCachedCapture = false;
						target.cachedStatic = false;
						target.cachedDrawKeys.clear();
						target.state = TargetState::ColdFallback;
					}
				} else {
					target.state = TargetState::ColdFallback;
				}

				target.frameCapturedTris = 0u;
				target.frameSubmeshCount = 0u;
				target.frameHasSkinned = false;
				target.frameInFirstPerson = false;
				target.frameAppendedStatic = false;
				target.frameDrawKeys.clear();
				target.frameSeenStaticKeys.clear();
				target.frameRootValid = false;
			}
		}

		bool ResolveForEmit(
			uint32_t a_emitterIndex,
			std::shared_ptr<GPUParticlesMeshEmission::Surface>& a_outSurface,
			DirectX::XMFLOAT4X4& a_outTransform,
			bool& a_outApplyTransform) const
		{
			if (a_emitterIndex >= emitterToTarget.size())
				return false;
			const int32_t ti = emitterToTarget[a_emitterIndex];
			if (ti < 0 || static_cast<size_t>(ti) >= targets.size())
				return false;
			const auto& target = targets[static_cast<size_t>(ti)];
			if (target.state == TargetState::ColdFallback || !target.surface || target.surface->triangleCount == 0u)
				return false;
			a_outSurface = target.surface;
			a_outTransform = target.deltaTransform;
			a_outApplyTransform = true;
			return true;
		}

		std::string DescribeEmitterStatus(uint32_t a_emitterIndex) const
		{
			if (a_emitterIndex >= emitterToTarget.size())
				return "Cold Fallback";
			const int32_t ti = emitterToTarget[a_emitterIndex];
			if (ti < 0 || static_cast<size_t>(ti) >= targets.size())
				return "Cold Fallback (no target)";
			const auto& target = targets[static_cast<size_t>(ti)];
			char areaBuf[32]{};
			if (target.surface && target.surface->hasCachedArea)
				std::snprintf(areaBuf, sizeof(areaBuf), ", area=%.0f", target.surface->cachedTotalArea);
			char buf[160]{};
			switch (target.state) {
			case TargetState::Live:
				std::snprintf(buf, sizeof(buf), "SO Live (%u tris, %u submeshes%s%s%s)",
					target.cachedTris, target.lastSubmeshes,
					target.cachedStatic ? ", static cached" : "",
					target.rootFallback ? ", root fallback" : "",
					areaBuf);
				return buf;
			case TargetState::OffscreenCached:
				std::snprintf(buf, sizeof(buf), "Offscreen Cached (%u tris%s)", target.cachedTris, areaBuf);
				return buf;
			default:
				return "Cold Fallback";
			}
		}

		void Reset()
		{
			targets.clear();
			emitterToTarget.clear();
			pending = {};
			windowDepth = 0u;
			inFirstPerson = false;
			worldEyeValid = false;
			loggedFirstPersonOrigin = false;
			targetCapWarned = false;
			active.store(false, std::memory_order_relaxed);
		}

	private:
		struct PendingDraw
		{
			const RE::BSShader* shader = nullptr;
			const RE::BSGeometry* geometry = nullptr;
			uint32_t frame = 0;
			bool skinned = false;
			uint32_t targetCount = 0;
			std::array<uint32_t, 4> targets{};
		};

		std::atomic<bool> active{ false };
		uint32_t windowDepth = 0u;
		bool inFirstPerson = false;
		RE::NiPoint3 worldEyeSnapshot{};
		bool worldEyeValid = false;
		bool loggedFirstPersonOrigin = false;
		bool targetCapWarned = false;
		PendingDraw pending{};
		std::vector<Target> targets;
		std::vector<int32_t> emitterToTarget;
	};
}
