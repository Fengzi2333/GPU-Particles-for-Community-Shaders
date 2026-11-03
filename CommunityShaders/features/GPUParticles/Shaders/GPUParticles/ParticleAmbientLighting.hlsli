#ifndef __GPUPARTICLES_PARTICLEAMBIENTLIGHTING_HLSLI__
#define __GPUPARTICLES_PARTICLEAMBIENTLIGHTING_HLSLI__

#include "Common/Color.hlsli"
#include "Common/SharedData.hlsli"
#include "Common/Spherical Harmonics/SphericalHarmonics.hlsli"
#include "GPUParticles/ParticleLightingComposition.hlsli"
#if defined(IBL)
#include "IBL/IBL.hlsli"
#endif
#if defined(SKYLIGHTING)
#include "Skylighting/Skylighting.hlsli"
#endif
#if defined(SSGI)
Texture2D<float4> GPUParticles_SsgiYTexture : register(t11);
Texture2D<float4> GPUParticles_SsgiCoCgTexture : register(t12);
#endif

// World up is independent of the billboard and camera orientation.
static const float3 GPUParticles_UpNormal = float3(0.0f, 0.0f, 1.0f);

// Correct SH, then replace it with valid DALC/IBL; return only remaining occlusion.
void GPUParticles_EvaluateAmbientLighting(
	float3 a_particleCenterWS, float3 a_cameraWS,
	out float3 a_ambient, out float a_probeVisibility)
{
	a_ambient = Color::Ambient(max(0.0f, SharedData::GetAmbient(GPUParticles_UpNormal)));
	a_probeVisibility = 1.0f;
#if defined(SKYLIGHTING)
	{
		const float3 positionRelativeToCamera = a_particleCenterWS - a_cameraWS;
		const sh2 probeSH = Skylighting::Sample(positionRelativeToCamera, GPUParticles_UpNormal);
		a_probeVisibility = Skylighting::EvaluateDiffuse(probeSH, GPUParticles_UpNormal);
	}
#endif
#if defined(IBL)
	// Dimensions distinguish missing producer inputs from valid black SH.
	uint environmentWidth, environmentHeight, skyWidth, skyHeight;
	ImageBasedLighting::EnvIBLTexture.GetDimensions(environmentWidth, environmentHeight);
	ImageBasedLighting::SkyIBLTexture.GetDimensions(skyWidth, skyHeight);
	const bool hasEnvironment = environmentWidth >= 3 && environmentHeight >= 1;
	const bool hasSky = skyWidth >= 3 && skyHeight >= 1;
	if (SharedData::iblSettings.EnableIBL && (hasEnvironment || hasSky) &&
		(SharedData::iblSettings.DALCMode >= 2 || hasEnvironment) &&
		(SharedData::InInterior || hasSky)) {
		a_ambient = ImageBasedLighting::GetDiffuseIBLOccluded(
			a_ambient, -GPUParticles_UpNormal, a_probeVisibility);
		// IBL has already applied its mode-specific visibility once.
		a_probeVisibility = 1.0f;
	}
#endif
}

// Retain the disabled background gather without changing slots or decode.
float3 GPUParticles_EvaluateIndirectLighting(float2 a_pixelCoord)
{
	float3 indirect = float3(0.0f, 0.0f, 0.0f);
#if defined(SSGI)
	if (GPUParticles_SsgiIndirectWeight > 0.0f) {
		const uint2 pixel = uint2(a_pixelCoord);
		const float4 ssgiIlYSh = GPUParticles_SsgiYTexture[pixel];
		float ssgiIlY = 0.0f;
		if (abs(ssgiIlYSh.x) > 1e-6f)
			ssgiIlY = SphericalHarmonics::SHHallucinateZH3Irradiance(ssgiIlYSh, GPUParticles_UpNormal);
		const float2 ssgiIlCoCg = GPUParticles_SsgiCoCgTexture[pixel].xy;
		indirect = max(0.0f, Color::YCoCgToRGB(float3(ssgiIlY, ssgiIlCoCg)));
	}
#endif
	return indirect;
}

#endif  // __GPUPARTICLES_PARTICLEAMBIENTLIGHTING_HLSLI__
