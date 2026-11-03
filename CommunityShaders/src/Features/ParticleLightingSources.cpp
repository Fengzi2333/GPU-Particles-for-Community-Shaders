#include "PCH.h"
#include "ParticleLightingSources.h"
#include "Deferred.h"
#include "State.h"
#include "IBL.h"
#include "ScreenSpaceGI.h"
#include "Skylighting.h"
#include "VolumetricShadows.h"
#include <tuple>

namespace ParticleLighting
{
	static_assert(PixelInputs::resourceSlots[2] == VolumetricShadows::kSharedShadowMapShaderSlot);
	Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> CaptureDirectionalShadowMap(ID3D11DeviceContext* context)
	{
		Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> map;
		context->PSGetShaderResources(VolumetricShadows::kSharedShadowMapShaderSlot, 1, map.GetAddressOf());
		return map;
	}

	TermState CaptureDirectionalShadowState(uint32_t frame, ID3D11ShaderResourceView* publishedMap)
	{
		return DirectionalShadowState(frame, globals::features::volumetricShadows.loaded, publishedMap != nullptr,
			globals::deferred && globals::deferred->directionalShadowLights && globals::deferred->directionalShadowLights->srv.get(),
			globals::features::volumetricShadows.shadowMapGeneration);
	}

	PixelInputs CapturePixelInputs(ID3D11DeviceContext* context, Frame& frame)
	{
		PixelInputs inputs;
		if (globals::state) {
			if (globals::state->sharedDataCB) inputs.constants[0] = globals::state->sharedDataCB->CB();
			if (globals::state->featureDataCB) inputs.constants[1] = globals::state->featureDataCB->CB();
		}
		if (globals::game::perFrame.address()) inputs.constants[2] = *globals::game::perFrame;
		// Compatibility bindings only: particle background SSGI weight remains zero.
		const auto ssgi = globals::features::screenSpaceGI.GetOutputTextures();
		inputs.resources[0] = std::get<1>(ssgi);
		inputs.resources[1] = std::get<2>(ssgi);
		// This slot is a declared VolumetricShadows publication, not arbitrary pass residue.
		inputs.resources[2] = CaptureDirectionalShadowMap(context);
		const auto ibl = globals::features::ibl.GetParticleDiffuseResources();
		inputs.resources[4] = ibl[0];
		inputs.resources[5] = ibl[1];
		if (globals::features::skylighting.loaded && globals::features::skylighting.texProbeArray)
			inputs.resources[3] = globals::features::skylighting.texProbeArray->srv.get();
		if (globals::deferred && globals::deferred->directionalShadowLights)
			inputs.resources[6] = globals::deferred->directionalShadowLights->srv.get();
		SetPixelStates(frame, inputs.constants[0] && inputs.constants[1] && inputs.constants[2],
			ibl[0] && ibl[1], inputs.resources[3] != nullptr, globals::features::volumetricShadows.loaded,
			inputs.resources[2] != nullptr, inputs.resources[6] != nullptr, globals::features::volumetricShadows.shadowMapGeneration);
		if (!frame.directionalShadow.available) {
			inputs.resources[2].Reset();
			inputs.resources[6].Reset();
		}
		return inputs;
	}
}
