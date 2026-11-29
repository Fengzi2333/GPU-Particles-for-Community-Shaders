#ifndef __SURFACE_COMPOSITION_HLSLI__
#define __SURFACE_COMPOSITION_HLSLI__

#include "Common/Color.hlsli"

// Deferred surface output contract (opt-in: DEFERRED_SURFACE_COMPOSITION).
// The native Lighting PS still owns material/light evaluation and its eight MRTs.
// Main is native-full diffuse in the Lighting working domain, not output-linear.
// Masks = (SourceMarker, solar transmittance, native directional ambient Y).
// Source Masks2 = (counterfactual diffuse working RGB, 1), requiring RGBA32_FLOAT.
// The endpoint removes only this Mesh source's solar diffuse. Mirrored native
// decals blend the same native result D into Main and Masks2; D is not given
// the underlying Mesh transmittance. Alpha is blend coverage, not endpoint RGB.
// Non-source pixels retain native Masks2.r = 1 - vertexAO. The decal bridge
// preserves that channel in the original R16_UNORM target before source draws;
// opt-in Composite reads the published original target at t16 for every pixel.
// Missing publication uses neutral source AO, or quantized native Masks2.r.
// SpecularTexture is output-linear additive radiance: native specular (whose sun
// alone is attenuated once by its producer) plus independent surface emission.
// Unlit writes Main/albedo/reflectance = 0 and BaseColor + Emission to that same
// additive output. Neither independent emission nor Unlit enters diffuse AO or T.
namespace SurfaceComposition
{
	static const float SourceMarker = 2.0;

	bool IsSource(float marker)
	{
		return marker == SourceMarker;
	}

	// The marker is not skin/subsurface weight. Invalid native masks likewise
	// contribute no scattering; ordinary native [0, 1] values remain unchanged.
	float SubsurfaceAmount(float nativeMask)
	{
		return isfinite(nativeMask) && nativeMask >= 0.0 && nativeMask <= 1.0 ? nativeMask : 0.0;
	}

	bool IsValidDiffuse(float3 color)
	{
		return all(isfinite(color)) && all(color >= 0.0);
	}

	bool IsValidSource(float3 nativeFull, float3 noSun, float transmittance)
	{
		return IsValidDiffuse(nativeFull) && IsValidDiffuse(noSun) &&
			isfinite(transmittance) && transmittance >= 0.0 && transmittance <= 1.0;
	}

	// Preserve native UNORM16 vertex-AO storage precision when the shared target
	// is upgraded to float4. round() uses nearest-even; the conversion is checked
	// against an actual R16_UNORM render target in the WARP regression fixture.
	// This preserves its quantization bins, not bit-identical float loads: the
	// float normalization can differ by one float ULP from the texture decoder.
	float NativeInverseVertexAO(float inverseVertexAO)
	{
		return round(saturate(inverseVertexAO) * 65535.0) / 65535.0;
	}

#if defined(PSHADER) || defined(CSHADER) || defined(COMPUTESHADER)
	// Exactly the native deferred SSGI diffuse operation/order. The caller owns
	// ambient reconstruction and adds SSGI indirect irradiance once afterwards.
	float3 DiffuseWithSSGIAO(float3 diffuseColor, float3 directionalAmbientColor, float3 multiBounceSSGIAo)
	{
		float maxScale = 1.0;
		if (directionalAmbientColor.x > 0.0)
			maxScale = min(maxScale, diffuseColor.x / directionalAmbientColor.x);
		if (directionalAmbientColor.y > 0.0)
			maxScale = min(maxScale, diffuseColor.y / directionalAmbientColor.y);
		if (directionalAmbientColor.z > 0.0)
			maxScale = min(maxScale, diffuseColor.z / directionalAmbientColor.z);
		directionalAmbientColor *= maxScale;

		diffuseColor = max(0.0, diffuseColor - directionalAmbientColor);
		float3 linDiffuseColor = Color::IrradianceToLinear(diffuseColor);
		linDiffuseColor *= sqrt(multiBounceSSGIAo);
		diffuseColor = Color::IrradianceToGamma(linDiffuseColor);
		diffuseColor += Color::IrradianceToGamma(Color::IrradianceToLinear(directionalAmbientColor) * multiBounceSSGIAo);
		linDiffuseColor = Color::IrradianceToLinear(diffuseColor);
		return linDiffuseColor;
	}
#endif

	// Both endpoints (including the same mirrored native decal D) have already
	// traversed identical native nonlinear composition. Only the Mesh source's
	// solar difference is attenuated; this must not run in working space.
	float3 WithSunTransmittance(float3 nativeFullLinear, float3 noSunLinear, float transmittance)
	{
		return noSunLinear + transmittance * (nativeFullLinear - noSunLinear);
	}
}

#endif
