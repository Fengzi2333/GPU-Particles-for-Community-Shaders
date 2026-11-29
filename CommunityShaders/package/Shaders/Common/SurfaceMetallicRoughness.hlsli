#ifndef SURFACE_METALLIC_ROUGHNESS_HLSLI
#define SURFACE_METALLIC_ROUGHNESS_HLSLI

#include "Common/PBRMath.hlsli"
#include "Common/Shading.hlsli"
#include "Common/Color.hlsli"

// Engine-material-permutation independent subset of Common/PBR.hlsli.
// No texture, producer, shadow or feature-slot ownership is implied by this API.
namespace SurfaceMetallicRoughness
{
	struct Material
	{
		float3 baseColor;
		float3 diffuseColor;
		float3 F0;
		float roughness;
		float ambientOcclusion;
	};

	struct Lobes
	{
		float3 diffuse;
		float3 specular;
	};

	// Finite inputs required. BaseColor/F0 are reflectances, not irradiance.
	// BaseColor must match PBR MaterialProperties.BaseColor: decoded linear with
	// LL on; legacy PBR working color with LL off (for an sRGB-decoded SRV,
	// ENABLE_LL ? sampledLinear : Color::LinearToSrgb(sampledLinear), exactly the
	// TRUE_PBR Color::Diffuse branch, without defining TRUE_PBR). Do not call the
	// vanilla Color::Diffuse branch, which applies different material modifiers.
	// F0 and scalar maps are linear data. Caller owns texture/tint preparation.
	Material CreateMaterial(float3 baseColor, float metallic, float perceptualRoughness,
		float ambientOcclusion, float3 dielectricF0)
	{
		Material material;
		material.baseColor = saturate(baseColor);
		metallic = saturate(metallic);
		material.diffuseColor = material.baseColor * (1 - metallic);
		material.F0 = lerp(saturate(dielectricF0), material.baseColor, metallic);
		material.roughness = clamp(perceptualRoughness, PBR::Constants::MinRoughness, PBR::Constants::MaxRoughness);
		material.ambientOcclusion = saturate(ambientOcclusion);
		return material;
	}

	// Optional producer-boundary conversion ONLY for Color::DirectionalLight /
	// PointLight evaluated WITHOUT TRUE_PBR (before NdotL/VanillaNormalization).
	// Matches Color::Light's TRUE_PBR compensation: LL on = 1, off = PI.
	// Do NOT call for an already-PBR light or an already accumulated particle RGB.
	// PS/CS callers must bind the current CS FeatureData b6 (runtime ENABLE_LL).
	float3 FromTraditionalLight(float3 lightColor)
	{
		return lightColor * Color::PBRLightingCompensation;
	}

	// N,V,L are unit vectors in the SAME full 3D space; L points to the light.
	// Degenerate vectors reject the contribution. Caller owns normal mapping/TBN.
	// pbrLightColor has EXACTLY the Common/PBR DirectContext.lightColor contract:
	// LL on: linear CS irradiance; LL off: legacy CS PBR-compensated working color.
	// Use FromTraditionalLight once at a non-PBR producer boundary, OR provide an
	// already-PBR context color. No implicit gamma/PI/VanillaNormalization here.
	// Caller owns final Color::PBRLightingScale. Preserve the main PBR pass split:
	// Color::IrradianceToLinear converts accumulated diffuse, NOT direct specular
	// (Lighting.hlsl converts diffuse then adds specular). Do not gamma-convert
	// diffuse+specular together. In LL on, the irradiance conversion is identity.
	// visibility is native shadow*attenuation in the PBR working space.
	// A source-specific physical transmittance is composed after the caller's
	// diffuse conversion; LL-off IrradianceToLinear is nonlinear. Do not put L4 T
	// here and then assume the final linear solar diffuse is attenuated by T.
	// Outputs already include diffuseColor/F0: never multiply BaseColor again.
	Lobes EvaluateDirect(Material material, float3 N, float3 V, float3 L,
		float3 pbrLightColor, float visibility)
	{
		Lobes result = (Lobes)0;
		float normalLight = dot(N, L);
		if (normalLight <= 0 || dot(N, N) < EPSILON_LENGTH_SQ ||
			dot(V, V) < EPSILON_LENGTH_SQ || dot(L, L) < EPSILON_LENGTH_SQ)
			return result;
		float3 halfSum = V + L;
		if (dot(halfSum, halfSum) < EPSILON_LENGTH_SQ)
			return result;
		float3 H = normalize(halfSum);
		float NdotL = clamp(normalLight, EPSILON_DOT_CLAMP, 1);
		float NdotV = saturate(abs(dot(N, V)) + EPSILON_DOT_CLAMP);
		float3 F;
		float3 specular = PBR::SpecularMicrofacet(material.roughness, material.F0,
			NdotL, NdotV, saturate(dot(N, H)), saturate(dot(V, H)), F);
		float3 energy = pbrLightColor * saturate(visibility) * NdotL;
		result.diffuse = energy * BRDF::Diffuse_Lambert() * (1 - F) * material.diffuseColor;
		result.specular = energy * specular;
		return result;
	}

	// Same default-lobe/energy/AO semantics as PBR::GetIndirectLobeWeights,
	// with metallic diffuse removal. No environment texture is fabricated here.
	Lobes GetIndirectLobeWeights(Material material, float3 N, float3 V)
	{
		Lobes weights = (Lobes)0;
		if (dot(N, N) < EPSILON_LENGTH_SQ || dot(V, V) < EPSILON_LENGTH_SQ)
			return weights;
		float NdotV = saturate(dot(N, V));
		float2 environmentBRDF = BRDF::EnvBRDF(material.roughness, NdotV);
		float3 specularWeight = material.F0 * environmentBRDF.x + environmentBRDF.y;
		weights.diffuse = material.diffuseColor * (1 - specularWeight) *
			MultiBounceAO(material.baseColor, material.ambientOcclusion);
		weights.specular = specularWeight * SpecularOcclusion(NdotV,
			material.roughness * material.roughness, material.ambientOcclusion);
		return weights;
	}

	// Producer supplies convolved diffuse and roughness-prefiltered specular IBL
	// in the matching CS working space, with producer visibility already applied.
	// Missing producer = zero for that input. No sun T; AO is in weights only.
	Lobes EvaluateIndirect(Lobes weights, float3 diffuseIBL, float3 specularIBL)
	{
		Lobes result;
		result.diffuse = weights.diffuse * diffuseIBL;
		result.specular = weights.specular * specularIBL;
		return result;
	}

	// Independent emission, in the same working space as the caller's output.
	// Coverage/blend/fog belong to the main PS and must be applied only once.
	float3 EvaluateUnlit(float3 baseColor, float3 emission)
	{
		return baseColor + emission;
	}
}

#endif
