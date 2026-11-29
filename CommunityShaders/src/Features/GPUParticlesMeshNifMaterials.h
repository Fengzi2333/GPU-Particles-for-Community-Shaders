#pragma once
#include "GPUParticlesMeshNifRuntime.h"
#include "GPUParticlesMeshLoader.h"

namespace GPUParticlesMesh::Nif::Materials
{
	struct Mapped
	{
		Asset::MaterialSource material;
		Asset::Float2 scale{ 1, 1 }, offset{};
	};
	/** @brief Preserve the common material UV transform even when surface semantics are explicitly replaced. */
	inline Asset::Result<std::pair<Asset::Float2, Asset::Float2>> UV(RE::BSGeometry& geometry)
	{
		auto* property = geometry.GetGeometryRuntimeData().shaderProperty.get();
		if (!property) return std::pair{ Asset::Float2{ 1, 1 }, Asset::Float2{} };
		auto* shader = property;
		if (!shader || !shader->material) return Asset::Fail(Asset::ErrorCode::Material, "NIF cannot prove common material UV transform");
		const auto* material = shader->material;
		Asset::Float2 scale{ material->texCoordScale[0].x, material->texCoordScale[0].y };
		Asset::Float2 offset{ material->texCoordOffset[0].x, material->texCoordOffset[0].y };
		if (!Asset::Detail::Finite(scale) || !Asset::Detail::Finite(offset)) return Asset::Fail(Asset::ErrorCode::NonFinite, "NIF invalid UV transform");
		return std::pair{ scale, offset };
	}
	/** @brief Only exact vanilla vtables are admitted. Feature::kDefault is NOT a type proof.
	 * TruePBR/custom/effect materials require complete explicit mappings. No Ks/Ns conversion.
	 * Explicit mappings replace surface semantics only; common authored UV transforms remain baked.
	 */
	inline Asset::Result<Mapped> Map(RE::BSGeometry& geometry, std::string_view slot)
	{
		using namespace Asset;
		auto* property = geometry.GetGeometryRuntimeData().shaderProperty.get();
		if (!property || !property->GetRTTI() || std::string_view(property->GetRTTI()->GetName()) != "BSLightingShaderProperty")
			return Fail(ErrorCode::Material, "NIF shader requires explicit material mapping: " + std::string(slot));
		auto* shader = static_cast<RE::BSShaderProperty*>(property);
		if (shader->effectData || (geometry.GetGeometryRuntimeData().alphaProperty && geometry.GetGeometryRuntimeData().alphaProperty->GetAlphaTesting()))
			return Fail(ErrorCode::Material, "NIF dynamic effect/alpha-test requires explicit material replacement");
		auto* material = shader->material;
		if (!material || material->GetType() != RE::BSShaderMaterial::Type::kLighting)
			return Fail(ErrorCode::Material, "NIF non-lighting material requires explicit mapping");
		const auto table = *reinterpret_cast<const uintptr_t*>(material);
		const auto basic = REL::Relocation<uintptr_t>(RE::BSLightingShaderMaterial::VTABLE[0]).address();
		const auto glow = REL::Relocation<uintptr_t>(RE::BSLightingShaderMaterialGlowmap::VTABLE[0]).address();
		if (table != basic && table != glow) return Fail(ErrorCode::Material, "NIF custom/TruePBR/special material requires explicit mapping");
		using Flag = RE::BSShaderProperty::EShaderPropertyFlag;
		if (shader->flags.any(Flag::kModelSpaceNormals, Flag::kProjectedUV, Flag::kRefraction, Flag::kTempRefraction,
			Flag::kGrayscaleToPaletteColor, Flag::kGrayscaleToPaletteAlpha, Flag::kFalloff, Flag::kSoftLighting,
			Flag::kRimLighting, Flag::kBackLighting, Flag::kTreeAnim, Flag::kExternalEmittance))
			return Fail(ErrorCode::Material, "NIF unsupported static material flags require explicit mapping");
		auto* lighting = static_cast<RE::BSLightingShaderMaterialBase*>(material);
		auto textures = lighting->GetTextureSet();
		if (!textures) return Fail(ErrorCode::Material, "NIF lighting texture set missing");
		Mapped output; output.material.name = std::string(slot);
		output.material.baseColor[3] = lighting->materialAlpha;
		const auto texture = [&](RE::BSTextureSet::Texture index, TextureSource& target) -> Result<void> {
			const char* raw = textures->GetTexturePath(index);
			if (!raw || !*raw) return {};
			auto normalized = NifTextureReference(raw); if (!normalized) return std::unexpected(normalized.error());
			target.path = std::move(*normalized); return {};
		};
		if (auto valid = texture(RE::BSTextureSet::Texture::kDiffuse, output.material.baseColorTexture); !valid) return std::unexpected(valid.error());
		// Vanilla diffuse alpha is coverage, independent of the RGB color-space decode.
		output.material.opacityTexture.path = output.material.baseColorTexture.path;
		output.material.opacityTexture.channel = 3;
		if (auto valid = texture(RE::BSTextureSet::Texture::kNormal, output.material.normalTexture); !valid) return std::unexpected(valid.error());
		if (table == glow) if (auto valid = texture(RE::BSTextureSet::Texture::kGlowMap, output.material.emissionTexture); !valid) return std::unexpected(valid.error());
		auto* lightingProperty = static_cast<RE::BSLightingShaderProperty*>(shader);
		if (lightingProperty->emissiveColor) {
			const auto& color = *lightingProperty->emissiveColor;
			output.material.emission = { color.red * lightingProperty->emissiveMult, color.green * lightingProperty->emissiveMult, color.blue * lightingProperty->emissiveMult };
		}
		output.scale = { material->texCoordScale[0].x, material->texCoordScale[0].y };
		output.offset = { material->texCoordOffset[0].x, material->texCoordOffset[0].y };
		if (!Detail::Finite(output.scale) || !Detail::Finite(output.offset)) return Fail(ErrorCode::NonFinite, "NIF invalid UV transform");
		return output;
	}
}
