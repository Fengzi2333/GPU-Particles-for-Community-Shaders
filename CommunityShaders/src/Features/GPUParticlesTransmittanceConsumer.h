#pragma once
#include "GPUParticlesTransmittanceData.h"
#include "Utils/D3D.h"
#include <wrl/client.h>

namespace GPUParticlesTransmittance
{
	/** @brief b13 layout; control.x is exactly 1 only for a current, authorized scene field. Other control words are zero. */
	struct ConsumerConstants
	{
		DirectX::XMFLOAT4X4 projection[2]{}, inverse[2]{};
		DirectX::XMUINT4 configuration{}, batch{};
		DirectX::XMFLOAT4 sourceDepth{};
		DirectX::XMUINT4 control{};
	};
	static_assert(sizeof(ConsumerConstants) == 320);
	static_assert(offsetof(ConsumerConstants, projection) == 0 && offsetof(ConsumerConstants, inverse) == 128 &&
		offsetof(ConsumerConstants, configuration) == 256 && offsetof(ConsumerConstants, batch) == 272 &&
		offsetof(ConsumerConstants, sourceDepth) == 288 && offsetof(ConsumerConstants, control) == 304);

	class Consumer;
	/** @brief Pass-local reserved-slot guard. Revocation immediately releases saved own views; foreign state remains intact. */
	class ConsumerBindings
	{
		friend class Consumer;
		ID3D11DeviceContext* context;
		Consumer& owner;
		ConsumerBindings* previous = nullptr;
		ConsumerBindings* next = nullptr;
		std::array<Microsoft::WRL::ComPtr<ID3D11ShaderResourceView>, 3> views;
		std::array<Microsoft::WRL::ComPtr<ID3D11Buffer>, 3> buffers;
		std::array<bool, 3> ownedViews{}, ownedBuffers{};
		void (*revalidate)(void*);
		void* validationState;
		void DiscardOwned()
		{
			for (size_t stage = 0; stage < views.size(); ++stage) {
				if (ownedViews[stage]) views[stage].Reset();
				if (ownedBuffers[stage]) buffers[stage].Reset();
			}
		}
	public:
		/** @brief Owner must outlive this render-thread guard. Optional callback rechecks live scene identity before restoration. */
		ConsumerBindings(ID3D11DeviceContext* c, Consumer& consumer, void (*validate)(void*) = nullptr, void* state = nullptr);
		ConsumerBindings(const ConsumerBindings&) = delete;
		ConsumerBindings& operator=(const ConsumerBindings&) = delete;
		/** @brief Restores only still-valid own state and exact foreign state, without any upload of neutral constants. */
		~ConsumerBindings();
	};

	/** @brief Owns only a small dynamic CB and CPU upload identity; never retains a borrowed field/SRV. */
	class Consumer
	{
		friend class ConsumerBindings;
		Microsoft::WRL::ComPtr<ID3D11Buffer> buffer;
		Identity identity{};
		ConsumerConstants uploaded{};
		uint64_t outputGeneration = 0, lightGeneration = 0;
		// Address token only: never dereferenced/AddRef'ed. Explicit publication invalidation clears it before resource release.
		uintptr_t boundViewIdentity = 0;
		ConsumerBindings* guards = nullptr;
		bool uploadValid = false, failed = false;
		static void Set(ID3D11DeviceContext* c, ID3D11ShaderResourceView* view, ID3D11Buffer* constants)
		{
			c->VSSetShaderResources(126, 1, &view); c->PSSetShaderResources(126, 1, &view); c->CSSetShaderResources(126, 1, &view);
			c->VSSetConstantBuffers(13, 1, &constants); c->PSSetConstantBuffers(13, 1, &constants); c->CSSetConstantBuffers(13, 1, &constants);
		}
	public:
		Consumer() = default;
		Consumer(const Consumer&) = delete;
		Consumer& operator=(const Consumer&) = delete;
		/** @brief Revokes context/guard authority immediately, but preserves unchanged uploaded bytes and their CPU identity. */
		void Unbind(ID3D11DeviceContext* c)
		{
			for (auto* guard = guards; guard; guard = guard->next) guard->DiscardOwned();
			if (c) Set(c, nullptr, nullptr);
		}
		/** @brief Publication invalidation also discards upload eligibility, without clearing the resource failure latch. */
		void Invalidate(ID3D11DeviceContext* c)
		{
			Unbind(c);
			uploadValid = false; identity = {}; outputGeneration = lightGeneration = 0; boundViewIdentity = 0;
		}
		/** @brief Explicit resource/cache reset permits retry; per-frame invalidation does not. */
		void Reset(ID3D11DeviceContext* c)
		{
			Invalidate(c); buffer.Reset(); failed = false;
		}
		/** @brief Binds a strictly queried field or neutral null slots. Transient gates never invalidate the upload cache. */
		void Bind(ID3D11Device* device, ID3D11DeviceContext* context, bool sceneEnabled, const Field& field) noexcept
		{
			if (!context) return;
			if (!sceneEnabled || !field || failed) { Unbind(context); return; }
			try {
				if (!device || !field.configuration.Bytes()) { Unbind(context); return; }
				ConsumerConstants constants{};
				std::memcpy(&constants, &field.constants, sizeof(Constants));
				constants.control.x = 1;
				if (!buffer) {
					D3D11_BUFFER_DESC description{};
					description.ByteWidth = sizeof(ConsumerConstants); description.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
					description.Usage = D3D11_USAGE_DYNAMIC; description.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
					if (FAILED(device->CreateBuffer(&description, nullptr, &buffer))) { failed = true; Invalidate(context); return; }
					Util::SetResourceName(buffer.Get(), "GPUParticles::TransmittanceConsumerConstants");
				}
				if (!uploadValid || !(identity == field.identity) || outputGeneration != field.outputGeneration ||
					lightGeneration != field.lightGeneration || std::memcmp(&uploaded, &constants, sizeof(constants)) != 0) {
					// Discard every saved own SRV/CB before rewriting the shared CB; never restore an old-view/new-constants pair.
					Unbind(context);
					D3D11_MAPPED_SUBRESOURCE mapped{};
					if (FAILED(context->Map(buffer.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped))) { failed = true; Invalidate(context); return; }
					std::memcpy(mapped.pData, &constants, sizeof(constants)); context->Unmap(buffer.Get(), 0);
					identity = field.identity; outputGeneration = field.outputGeneration; lightGeneration = field.lightGeneration;
					uploaded = constants; uploadValid = true;
				}
				boundViewIdentity = reinterpret_cast<uintptr_t>(field.prefix);
				Set(context, field.prefix, buffer.Get());
			} catch (...) { failed = true; Invalidate(context); }
		}
	};

	inline ConsumerBindings::ConsumerBindings(ID3D11DeviceContext* c, Consumer& consumer, void (*validate)(void*), void* state) :
		context(c), owner(consumer), revalidate(validate), validationState(state)
	{
		if (c) {
			c->VSGetShaderResources(126, 1, &views[0]); c->PSGetShaderResources(126, 1, &views[1]); c->CSGetShaderResources(126, 1, &views[2]);
			c->VSGetConstantBuffers(13, 1, &buffers[0]); c->PSGetConstantBuffers(13, 1, &buffers[1]); c->CSGetConstantBuffers(13, 1, &buffers[2]);
		}
		for (size_t stage = 0; stage < views.size(); ++stage) {
			ownedViews[stage] = owner.boundViewIdentity != 0 && reinterpret_cast<uintptr_t>(views[stage].Get()) == owner.boundViewIdentity;
			ownedBuffers[stage] = buffers[stage] && buffers[stage].Get() == owner.buffer.Get();
		}
		next = owner.guards;
		if (next) next->previous = this;
		owner.guards = this;
	}

	inline ConsumerBindings::~ConsumerBindings()
	{
		// The actual dispatch/draw may change light/menu/settings without explicitly calling Bind.
		try { if (revalidate) revalidate(validationState); }
		catch (...) { owner.Unbind(context); }
		if (previous) previous->next = next;
		else owner.guards = next;
		if (next) next->previous = previous;
		if (!context) return;
		auto* v = views[0].Get(); context->VSSetShaderResources(126, 1, &v);
		v = views[1].Get(); context->PSSetShaderResources(126, 1, &v);
		v = views[2].Get(); context->CSSetShaderResources(126, 1, &v);
		auto* b = buffers[0].Get(); context->VSSetConstantBuffers(13, 1, &b);
		b = buffers[1].Get(); context->PSSetConstantBuffers(13, 1, &b);
		b = buffers[2].Get(); context->CSSetConstantBuffers(13, 1, &b);
	}
}
