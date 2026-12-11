#include "GPUParticles.h"

#include <Windows.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cwctype>
#include <fstream>
#include <optional>
#include <set>
#include <sstream>
#include <tuple>

#include <DirectXTex.h>
#include <RE/B/BSFogProperty.h>

#include "Deferred.h"
#include "ShaderCache.h"
#include "Effects11.h"
#include "Effects11/D3D11StateBackup.h"
#include "GPUParticlesSpritePrep.h"
#include "GPUParticlesMaterialTexture.h"
#include "GPUParticlesMaterialBindings.h"
#include "GPUParticlesShadowAnchorDecision.h"
#include "GPUParticlesUtilityProbe.h"
#include "GPUParticlesStateBackup.h"
#include "GPUParticlesUpdateBindings.h"
#include "GPUParticlesContactNative.h"
#include "GPUParticlesNativeInputs.h"
#include "GPUParticlesCrossBindings.h"
#include "HDRDisplay.h"
#include "IBL.h"
#include "ScreenSpaceGI.h"
#include "Skylighting.h"
#include "Upscaling.h"
#include "Utils/D3D.h"
#include "Utils/FileSystem.h"
#include "Utils/Game.h"
#include "Utils/LinearClampSampler.h"
#include "VolumetricShadows.h"
#include "ParticleLightingSources.h"
#include "GPUParticlesPointLighting.h"
#include "ParticleShadowRuntime.h"
#include "GPUParticlesMeshMainRuntime.h"
#include "GPUParticlesMeshDrawBindings.h"
#include "GPUParticlesShadowRoute.h"
#include "DynamicCubemaps.h"
#include "CloudShadows.h"
#include "ExponentialHeightFog.h"
#include "InverseSquareLighting.h"
#include "LightLimitFix.h"
#include "LinearLighting.h"
#include "ScreenSpaceShadows.h"
#include "TerrainBlending.h"
#include "TerrainShadows.h"

#include "../I18n/I18n.h"

#define I18N_KEY_PREFIX "feature.gpu_particles."

NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(
	GPUParticles::NodeAttachmentSpec,
	emitterFile,
	source,
	path,
	label,
	rotateDirection,
	anchor)

NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(
	GPUParticles::Settings,
	Enabled,
	MeshGpuPeakBytes,
	MeshTrianglesPerGroup,
	MeshCpuPeakBytes,
	MeshFileBytes,
	MeshVertices,
	MeshTriangles,
	MeshMaterials,
	MeshSubmeshes,
	MeshHierarchyDepth,
	MeshLineBytes,
	MeshPolygonWork,
	DirectionalTransmittance,
	EnableParticleSceneLighting,
	MaxParticleSceneLights,
	SceneProxyTemporalWeight,
	EnableScreenSpaceBounce,
	TransparentMotionVectors,
	FrustumCulling,
	Scale,
	UseTextureColor,
	DepthOcclusion,
	DepthFuncMode,
	SoftParticleUVPath,
	FollowPlayer,
	FollowOffsetX,
	FollowOffsetY,
	FollowOffsetZ,
	DepthSort,
	ParticleCapacity,
	ProjectionProbe,
	CameraOriginProbe,
	MatrixSourceProbe,
	DebugTintMagenta,
	InjectX,
	InjectY,
	InjectZ,
	DynamicSurfaceBounceSlots,
	DynamicCollisionOverflowPolicy,
	Attachments)

namespace
{
	// Public CS target/consumer growth is a single global charge, never repeated in retired Mesh owners.
	uint64_t MeshSharedSurfaceBytes() noexcept
	{
		return (globals::deferred ? globals::deferred->SurfaceCompositionAllocatedBytes() : 0) +
			(globals::features::terrainBlending.finalSceneDepthPublicationShader ? 4096ull : 0) +
			(globals::features::terrainBlending.meshOffPrepassDepthShader ? 4096ull : 0);
	}

	/**
	 * @brief Saves one pixel shader sampler slot and puts the previous one back.
	 * @details Effects11Util::D3D11ScopedPostFxBackup - the state backup this feature
	 * draws inside - captures the pixel shader's sampler 0 only, so the sprite sampler
	 * bound at s1 needs its own save and restore. Same Get / Set / Release pattern the
	 * shared backup uses, because the slot belongs to the context.
	 */
	class ScopedPixelSamplerSlot
	{
	public:
		ScopedPixelSamplerSlot(ID3D11DeviceContext* a_context, UINT a_slot) :
			context(a_context),
			slot(a_slot)
		{
			context->PSGetSamplers(slot, 1, &saved);
		}

		~ScopedPixelSamplerSlot()
		{
			if (!context)
				return;
			context->PSSetSamplers(slot, 1, &saved);
			if (saved)
				saved->Release();
		}

		ScopedPixelSamplerSlot(ScopedPixelSamplerSlot const&) = delete;
		ScopedPixelSamplerSlot& operator=(ScopedPixelSamplerSlot const&) = delete;

	private:
		ID3D11DeviceContext* context = nullptr;
		UINT slot = 0;
		ID3D11SamplerState* saved = nullptr;
	};

	/**
	 * @brief Saves one pixel shader constant buffer slot and puts the previous one back.
	 * @details Used by the standalone anchor probe's temporary b0 binding. The main
	 * lighting slots are owned together by ParticleLighting::PixelBindings.
	 * PSGetConstantBuffers hands out a reference, released by the destructor.
	 */
	class ScopedPixelConstantBufferSlot
	{
	public:
		ScopedPixelConstantBufferSlot(ID3D11DeviceContext* a_context, UINT a_slot) :
			context(a_context),
			slot(a_slot)
		{
			context->PSGetConstantBuffers(slot, 1, &saved);
		}

		~ScopedPixelConstantBufferSlot()
		{
			if (!context)
				return;
			context->PSSetConstantBuffers(slot, 1, &saved);
			if (saved)
				saved->Release();
		}

		ScopedPixelConstantBufferSlot(ScopedPixelConstantBufferSlot const&) = delete;
		ScopedPixelConstantBufferSlot& operator=(ScopedPixelConstantBufferSlot const&) = delete;

	private:
		ID3D11DeviceContext* context = nullptr;
		UINT slot = 0;
		ID3D11Buffer* saved = nullptr;
	};

	/**
	 * @brief Why the directional shadow can or cannot be read this frame.
	 * @details The shadow needs three things, and every one of them may be missing:
	 * the volumetric shadow feature has to be loaded (it is the feature that produces
	 * the variance shadow map), the map itself has to be there (the feature publishes
	 * one only when the engine rendered a shadow map), and the directional shadow data
	 * (the cascade splits and the projections) has to exist.
	 *
	 * A shadow that is not there is not read at all. A variance shadow map that reads
	 * as zero says "everything is in shadow", so reading a missing one would turn every
	 * lit particle black rather than leaving it alone.
	 *
	 * The reason is returned rather than a plain yes or no, because the shadow
	 * diagnostic draws magenta when there is nothing to show and the panel then says
	 * WHICH of the three is missing.
	 */
	GPUParticles::ShadowAvailability ShadowAvailabilityOf(const ParticleLighting::TermState& state)
	{
		if (state.available) return GPUParticles::ShadowAvailability::Available;
		if (std::strcmp(state.reason, "no_feature") == 0) return GPUParticles::ShadowAvailability::NoFeature;
		if (std::strcmp(state.reason, "no_map") == 0) return GPUParticles::ShadowAvailability::NoMap;
		return GPUParticles::ShadowAvailability::NoLightData;
	}

	GPUParticles::ShadowAvailability EvaluateShadowAvailability(ID3D11ShaderResourceView* publishedMap)
	{
		return ShadowAvailabilityOf(ParticleLighting::CaptureDirectionalShadowState(globals::state->frameCount, publishedMap));
	}

	/**
	 * @brief The shadow input's state in the terms the shared decision speaks.
	 * @details The shared decision (GPUParticlesShadowAnchorDecision.h) does not
	 * know about the three reasons the shadow can be missing - it only needs to
	 * know whether it is there. This is the one place that translation happens.
	 */
	GPUParticlesShadowAnchor::ShadowAnchorInput ShadowAnchorInputOf(GPUParticles::ShadowAvailability a_availability)
	{
		return a_availability == GPUParticles::ShadowAvailability::Available
			? GPUParticlesShadowAnchor::ShadowAnchorInput::Available
			: GPUParticlesShadowAnchor::ShadowAnchorInput::Unavailable;
	}

	/** @brief Folder scanned for emitter definitions, relative to the game root. */
	constexpr const wchar_t* kEmitterDirectory = L"Data\\SKSE\\Plugins\\GPUParticles\\Emitters";

	/**
	 * @brief Converts a path read out of an emitter INI into a wide string.
	 * @details CSimpleIniA hands its values out in the process code page (the INI parser
	 * converts its internal UTF-16 back to the ANSI code page), so the matching conversion
	 * back to UTF-16 for the Win32 file APIs is the ANSI one. UTF-8 is tried first
	 * because a UTF-8 byte sequence is rejected by the ANSI conversion whenever it
	 * carries a non ASCII character, and an INI that was written as UTF-8 is common
	 * enough to be worth reading correctly. A byte for byte widening is the last resort,
	 * which keeps an ASCII path working even in a hostile locale.
	 */
	std::filesystem::path ToWidePath(const std::string& a_path)
	{
		if (a_path.empty()) {
			return {};
		}

		const auto widen = [&a_path](UINT a_codePage, DWORD a_flags) -> std::wstring {
			const int needed = MultiByteToWideChar(a_codePage, a_flags, a_path.c_str(), static_cast<int>(a_path.size()), nullptr, 0);
			if (needed <= 0) {
				return {};
			}
			std::wstring wide(static_cast<std::size_t>(needed), L'\0');
			MultiByteToWideChar(a_codePage, a_flags, a_path.c_str(), static_cast<int>(a_path.size()), wide.data(), needed);
			return wide;
		};

		if (std::wstring wide = widen(CP_UTF8, MB_ERR_INVALID_CHARS); !wide.empty()) {
			return std::filesystem::path(std::move(wide));
		}
		if (std::wstring wide = widen(CP_ACP, 0); !wide.empty()) {
			return std::filesystem::path(std::move(wide));
		}
		return std::filesystem::path(std::wstring(a_path.begin(), a_path.end()));
	}

	/**
	 * @brief True when the path tries to walk out of the folder it is resolved against.
	 * @details These strings come out of a user editable INI, so "..\\..\\Windows\\System32"
	 * is a perfectly legal thing to type and a perfectly illegal thing to open. The check
	 * is on the components rather than on the whole string, so a file name that merely
	 * contains two dots is not mistaken for a traversal.
	 */
	bool ContainsParentTraversal(const std::filesystem::path& a_path)
	{
		for (const auto& part : a_path) {
			if (part.native() == L"..") {
				return true;
			}
		}
		return false;
	}

	/**
	 * @brief Strips a leading "Data" component from a content path.
	 * @details "Data\\textures\\fire.dds" and "textures\\fire.dds" name the same file, so
	 * the redundant prefix is removed rather than being turned into "Data\\Data\\...".
	 * Returns the path unchanged when it does not start with that component.
	 *
	 * @note The first component is removed with path::erase(begin()) and not with
	 * relative_path(): relative_path() only strips the root name and the root directory,
	 * so on a relative path it returns the path unchanged - using it here produced
	 * "Data\\Data\\..." and the emitter folder stopped being found entirely.
	 */
	std::filesystem::path StripDataPrefix(const std::filesystem::path& a_path)
	{
		if (a_path.empty() || a_path.is_absolute()) {
			return a_path;
		}

		const auto first = a_path.begin();
		if (first == a_path.end()) {
			return a_path;
		}

		std::wstring component = first->native();
		std::transform(component.begin(), component.end(), component.begin(), [](wchar_t a_character) {
			return static_cast<wchar_t>(std::towlower(a_character));
		});
		if (component != L"data") {
			return a_path;
		}

		// The first component is dropped by rebuilding the path from the remaining ones:
		// path has no "erase first component" operation (remove_filename() cuts the last
		// one, resize() truncates from the end as well), and relative_path() only strips
		// the root name and the root directory, so on a relative path it returns the path
		// unchanged - using it here produced "Data\\Data\\..." and the emitter folder
		// stopped being found entirely.
		std::filesystem::path stripped;
		for (auto rest = std::next(a_path.begin()); rest != a_path.end(); ++rest) {
			stripped /= *rest;
		}
		return stripped.empty() ? a_path : stripped;
	}

	/**
	 * @brief Joins candidate paths into one line for the log.
	 * @details A failed load is only actionable if it says where the loader looked, so the
	 * candidates are printed verbatim rather than summarised.
	 */
	std::string FormatCandidates(const std::vector<std::filesystem::path>& a_candidates)
	{
		if (a_candidates.empty()) {
			return "<no usable path>";
		}

		std::string result;
		for (const auto& candidate : a_candidates) {
			if (!result.empty()) {
				result += " | ";
			}
			result += candidate.string();
		}
		return result;
	}

	/**
	 * @brief Multiplies a row-major 4x4 by a 4-component vector, i.e. HLSL's `mul(matrix, vector)`.
	 * @details The engine's matrices are stored row major (`REX::W32::XMFLOAT4X4`, 16 contiguous
	 * floats) and every shader in the tree multiplies them with the vector on the right, so the
	 * CPU twin of that expression is this: row i of the result is row i of the matrix dotted with
	 * the vector. Spelled out rather than pulled in from DirectXMath so the readout cannot drift
	 * from the shader it is supposed to predict.
	 */
	float4 MulRowMajor(const float* a_matrix, const float4& a_vector)
	{
		float out[4];
		for (int row = 0; row < 4; ++row) {
			const float* m = a_matrix + row * 4;
			out[row] = m[0] * a_vector.x + m[1] * a_vector.y + m[2] * a_vector.z + m[3] * a_vector.w;
		}
		return float4(out[0], out[1], out[2], out[3]);
	}

	/**
	 * @brief Reads the engine's per frame constant buffer - the shader's register(b12) - back to
	 *        the CPU.
	 * @details The one thing the CPU cannot otherwise see is which `CameraView` / `CameraProj`
	 * the vertex shader is bound to while our draw runs, and the camera position probe is
	 * meaningless without them. The buffer is dynamic, so it rejects D3D11_MAP_READ directly and
	 * is copied into a staging mirror first. Callers are the settings panel (while its Debug
	 * section is on screen), one log line every 30th frame, and - since
	 * docs/issues/camera-space-saga.md section 39.11 - the draw itself, which is what made this
	 * the reference source: reading the live buffer is the only way to get the matrices the engine
	 * is actually using without deriving them. The copy is 4 KiB and the caller throttles it.
	 * @return False when there is no device, no engine buffer, or the copy / map failed; the
	 *         caller then reports "n/a" instead of a number it did not measure.
	 */
	bool ReadEnginePerFrameBuffer(globals::FrameBuffer& a_out)
	{
		auto device = globals::d3d::device;
		auto context = globals::d3d::context;
		ID3D11Buffer* enginePerFrame = *globals::game::perFrame;
		if (!device || !context || !enginePerFrame)
			return false;

		D3D11_BUFFER_DESC sourceDesc{};
		enginePerFrame->GetDesc(&sourceDesc);
		if (sourceDesc.ByteWidth == 0)
			return false;

		D3D11_BUFFER_DESC stagingDesc{};
		stagingDesc.Usage = D3D11_USAGE_STAGING;
		stagingDesc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
		stagingDesc.ByteWidth = sourceDesc.ByteWidth;
		ID3D11Buffer* staging = nullptr;
		if (FAILED(device->CreateBuffer(&stagingDesc, nullptr, &staging)) || !staging)
			return false;

		bool read = false;
		context->CopyResource(staging, enginePerFrame);
		D3D11_MAPPED_SUBRESOURCE mapped{};
		if (SUCCEEDED(context->Map(staging, 0, D3D11_MAP_READ, 0, &mapped))) {
			std::memcpy(&a_out, mapped.pData, std::min<size_t>(sourceDesc.ByteWidth, sizeof(globals::FrameBuffer)));
			context->Unmap(staging, 0);
			read = true;
		}
		staging->Release();
		return read;
	}

	/**
	 * @brief CPU twin of RenderVS.hlsl's projection: camera-relative position -> NDC.
	 * @details `mul(cameraView, float4(x, 1))`, then `mul(cameraProj, .)` and the perspective
	 * divide - field for field what the vertex shader does, so the panel's "predicted NDC" is a
	 * real prediction and not a paraphrase. Together with the measured cluster position from the
	 * DRAW probe it answers the one question left after every camera input was verified: does the
	 * vertex stage put the particle where the CPU thinks the matrices put it?
	 *
	 * It reads PerFrameData - this feature's own upload - rather than the engine's per frame
	 * buffer, because that is what the vertex shader projects with since
	 * docs/issues/camera-space-saga.md section 39.9; see GPUParticles::lastPerFrame. The engine's
	 * copy is still read back for the DIAGM line, so the two remain comparable as numbers.
	 * @return False when w <= 0, i.e. the point is on or behind the camera and has no screen
	 *         position at all.
	 */
	bool ProjectToNdcUploaded(const GPUParticles::PerFrameData& a_frame, const float3& a_cameraRelative, float2& a_ndc)
	{
		const float4 view = MulRowMajor(reinterpret_cast<const float*>(&a_frame.cameraView), float4(a_cameraRelative.x, a_cameraRelative.y, a_cameraRelative.z, 1.0f));
		const float4 clip = MulRowMajor(reinterpret_cast<const float*>(&a_frame.cameraProj), float4(view.x, view.y, view.z, 1.0f));
		if (clip.w <= 1e-6f)
			return false;

		a_ndc = float2(clip.x / clip.w, clip.y / clip.w);
		return true;
	}

	/**
	 * @brief Copies a 16 float engine matrix into a row major float4x4.
	 * @details The engine's Matrix lays its rows out contiguously and so does DirectXMath, so this
	 * is a straight copy. It is spelled out rather than done with a cast so both sides' layouts are
	 * named in one place: the previous round's failure was a derived matrix, not this copy.
	 */
	float4x4 ToMatrix(const float* a_source)
	{
		float4x4 out{};
		out._11 = a_source[0]; out._12 = a_source[1]; out._13 = a_source[2]; out._14 = a_source[3];
		out._21 = a_source[4]; out._22 = a_source[5]; out._23 = a_source[6]; out._24 = a_source[7];
		out._31 = a_source[8]; out._32 = a_source[9]; out._33 = a_source[10]; out._34 = a_source[11];
		out._41 = a_source[12]; out._42 = a_source[13]; out._43 = a_source[14]; out._44 = a_source[15];
		return out;
	}

	/**
	 * @brief Tells whether a pair of engine matrices carries anything at all.
	 * @details The CPU side mirror of the engine's per frame buffer is empty until the
	 * engine has unmapped into it at least once, and an all zero projection collapses
	 * the whole particle cloud into a single point. So the one case in which the
	 * mirror cannot be trusted is also the one case in which reading the buffer back
	 * from the GPU is worth its stall.
	 */
	bool HasUsableProjection(const float* a_view, const float* a_proj)
	{
		for (int index = 0; index < 16; ++index) {
			if (std::abs(a_view[index]) > 1e-6f || std::abs(a_proj[index]) > 1e-6f)
				return true;
		}
		return false;
	}

	/**
	 * @brief Projects a camera relative position through one pre-multiplied matrix.
	 * @details The counterpart of ProjectToNdcUploaded() for the MatrixSource::TerrainViewProj
	 * path, which is the matrix the terrain geometry draw projects with. It exists so the
	 * diagnostic can print where the same world point lands through each expression; a point at
	 * the camera agrees by construction and the two diverge in proportion to the offset, which is
	 * what tells "the pair is wrong" apart from "multiplying the pair is wrong".
	 * @return False when w <= 0, i.e. the point is on or behind the camera.
	 */
	bool ProjectViewProjToNdc(const float4x4& a_viewProj, const float3& a_cameraRelative, float2& a_ndc)
	{
		const float4 clip = MulRowMajor(reinterpret_cast<const float*>(&a_viewProj), float4(a_cameraRelative.x, a_cameraRelative.y, a_cameraRelative.z, 1.0f));
		if (clip.w <= 1e-6f)
			return false;

		a_ndc = float2(clip.x / clip.w, clip.y / clip.w);
		return true;
	}

	/** @brief Reads a float from an INI section, falling back when absent or malformed. */
	float GetIniFloat(CSimpleIniA& a_ini, const char* a_section, const char* a_key, float a_default)
	{
		const char* value = a_ini.GetValue(a_section, a_key);
		if (!value)
			return a_default;

		char* end = nullptr;
		const float parsed = std::strtof(value, &end);
		return end == value ? a_default : parsed;
	}

	/** @brief Reads an unsigned integer from an INI section, falling back when absent or malformed. */
	uint32_t GetIniUInt(CSimpleIniA& a_ini, const char* a_section, const char* a_key, uint32_t a_default)
	{
		const char* value = a_ini.GetValue(a_section, a_key);
		if (!value)
			return a_default;

		char* end = nullptr;
		const long parsed = std::strtol(value, &end, 10);
		return (end == value || parsed < 0) ? a_default : static_cast<uint32_t>(parsed);
	}

	/**
	 * @brief Reads a signed integer from an INI section, falling back when absent or malformed.
	 * @details Burst cycles are the one emitter value where a negative number carries
	 * meaning (-1 fires forever), so unlike GetIniUInt() this variant accepts one.
	 * Windows longs are 32 bit, so the narrowing back to int32_t is lossless.
	 */
	int32_t GetIniInt(CSimpleIniA& a_ini, const char* a_section, const char* a_key, int32_t a_default)
	{
		const char* value = a_ini.GetValue(a_section, a_key);
		if (!value)
			return a_default;

		char* end = nullptr;
		const long parsed = std::strtol(value, &end, 10);
		return end == value ? a_default : static_cast<int32_t>(parsed);
	}

	/** @brief Reads a string from an INI section, falling back when absent. */
	std::string GetIniString(CSimpleIniA& a_ini, const char* a_section, const char* a_key, const char* a_default)
	{
		const char* value = a_ini.GetValue(a_section, a_key);
		return value ? std::string(value) : std::string(a_default);
	}

	/** @brief Parses "x, y, z" into a vector, leaving the target untouched on failure. */
	bool ParseFloat3(const char* a_value, float3& a_out)
	{
		float x = 0.0f;
		float y = 0.0f;
		float z = 0.0f;
		if (std::sscanf(a_value, "%f , %f , %f", &x, &y, &z) != 3)
			return false;

		a_out = float3(x, y, z);
		return true;
	}

	/** @brief Case insensitive comparison, for the INI enum values ("Additive" == "additive"). */
	bool EqualsIgnoreCase(const std::string& a_lhs, const char* a_rhs)
	{
		size_t index = 0;
		for (; index < a_lhs.size() && a_rhs[index] != '\0'; index++) {
			const char lhs = static_cast<char>(std::tolower(static_cast<unsigned char>(a_lhs[index])));
			const char rhs = static_cast<char>(std::tolower(static_cast<unsigned char>(a_rhs[index])));
			if (lhs != rhs)
				return false;
		}

		return index == a_lhs.size() && a_rhs[index] == '\0';
	}

	/**
	 * @brief Reports an INI value this build does not implement, once, while the file loads.
	 * @details Keys like [Emitter] BlendMode, [Emitter] RenderMode and [Shape] Type are
	 * documented in the shipped INI but used to be dropped by the parser without a word,
	 * which turned "I set it and nothing changed" into an undiagnosable report
	 * (docs/particle-emission-pool.md section 14.2). The value stays unimplemented - the
	 * point is that the log now says so instead of quietly serving the default.
	 */
	void WarnUnimplementedValue(const std::string& a_emitterName, const char* a_section, const char* a_key, const std::string& a_value, const char* a_implemented)
	{
		logger::warn("[GPU Particles] Emitter '{}': [{}] {} = '{}' is not implemented, using '{}' instead",
			a_emitterName, a_section, a_key, a_value, a_implemented);
	}

	/**
	 * @brief One row of the data driven shape table.
	 * @details The parser only looks names up here; which keys a shape understands is
	 * decided by the generic [Shape] reader below, not by a per type branch. A new
	 * procedural shape therefore adds one row plus one EmitCS sampler, and the INI
	 * parser / emitter loop / draw loop stay untouched.
	 */
	struct ShapeKind
	{
		const char* name;
		GPUParticles::ShapeType type;
		uint32_t defaultMode;
		bool implemented;
	};

	constexpr ShapeKind kShapeKinds[] = {
		{ "sphere", GPUParticles::ShapeType::Sphere, GPUParticles::kShapeModeVolume, true },
		{ "point", GPUParticles::ShapeType::Sphere, GPUParticles::kShapeModeVolume, true },
		{ "box", GPUParticles::ShapeType::Box, GPUParticles::kShapeModeVolume, true },
		{ "cone", GPUParticles::ShapeType::Cone, GPUParticles::kShapeModeVolume, true },
		{ "cylinder", GPUParticles::ShapeType::Cylinder, GPUParticles::kShapeModeVolume, true },
		{ "pointcloud", GPUParticles::ShapeType::PointCloud, GPUParticles::kShapeModeSurface, true },
		{ "cloud", GPUParticles::ShapeType::PointCloud, GPUParticles::kShapeModeSurface, true },
		{ "mesh", GPUParticles::ShapeType::Mesh, GPUParticles::kShapeModeSurface, true },
	};

	bool FindShapeKind(const std::string& a_name, GPUParticles::ShapeType& a_typeOut, uint32_t& a_defaultModeOut, bool& a_implementedOut)
	{
		for (const auto& kind : kShapeKinds) {
			if (EqualsIgnoreCase(a_name, kind.name)) {
				a_typeOut = kind.type;
				a_defaultModeOut = kind.defaultMode;
				a_implementedOut = kind.implemented;
				return true;
			}
		}
		return false;
	}

	/**
	 * @brief Reads "Volume", "Surface", "Volume|Surface", "Both" or a comma list.
	 * @details The mode is a bit mask, not an either/or choice: a content author can
	 * ask for a volume, a surface, or both, and when both are on the shader picks one
	 * per particle with ShapeDefinition::surfaceBias. Sequential is accepted here too
	 * because it is the third bit of the same mask.
	 */
	bool ParseShapeMode(const std::string& a_value, uint32_t& a_modeOut)
	{
		uint32_t mode = 0;
		std::string token;

		const auto flush = [&]() {
			if (token.empty())
				return true;

			bool known = true;
			if (EqualsIgnoreCase(token, "volume")) {
				mode |= GPUParticles::kShapeModeVolume;
			} else if (EqualsIgnoreCase(token, "surface")) {
				mode |= GPUParticles::kShapeModeSurface;
			} else if (EqualsIgnoreCase(token, "both")) {
				mode |= GPUParticles::kShapeModeVolume | GPUParticles::kShapeModeSurface;
			} else if (EqualsIgnoreCase(token, "sequential")) {
				mode |= GPUParticles::kShapeModeSequential;
			} else {
				known = false;
			}
			token.clear();
			return known;
		};

		for (const char character : a_value) {
			if (character == '|' || character == ',' || character == ';' || std::isspace(static_cast<unsigned char>(character))) {
				if (!flush())
					return false;
			} else {
				token.push_back(character);
			}
		}

		if (!flush() || mode == 0)
			return false;

		a_modeOut = mode;
		return true;
	}
}

void GPUParticles::LoadEmitters(bool a_reloadAssets)
{
	GPUParticlesNativeInputs::Inputs::Get().Invalidate();
	InvalidateNativeContact(true);
	if (nativeContact) {
		// Rebuild replaces the whole pool before any consumer can read the new definitions.
		nativeContact->published = false;
		nativeContact->resetRanges = false;
		nativeContact->attempted = false;
	}
	nativeContactSlots = nativeContactEmitters = 0;
	if (meshRuntime) { meshRuntime->committed = false; if (meshRuntime->states) meshRuntime->states->Invalidate("configuration reload"); }
	InvalidateMeshSunShadowCapture("emitter reload");
	physicalInputs = {};
	frameLifecycle.Invalidate();
	InvalidateRibbon(true);
	InvalidateTransmittance();
	// Definitions own slot partitions and emission timelines. Even identical sizes must
	// discard the old live particles and freelist before using the new definitions.
	particlePoolRebuildPending = true;
	// Assets are keyed by path, so a capacity change (a_reloadAssets == false) keeps the
	// already loaded DDS / point cloud buffers and only rebuilds the definitions that
	// point at them. An explicit reload drops the caches first, which is also how a
	// texture or CSV edited on disk is picked up without restarting the game.
	if (a_reloadAssets) {
		volumeRenderer.ResetAssets();
		ClearEmitterTextures();
		ClearPointClouds();
	}

	emitters.clear();

	// The emitter folder is looked for in both of the forms an asset path can take, and
	// the first one that really holds emitter INIs wins. "Really holds" rather than "is a
	// directory": under a virtual file system the physical Data folder of the game
	// installation exists and is empty, while the mod's files only exist in the virtual
	// one - so a directory that is there but lists no INI has to be passed over rather
	// than accepted. A game that was started from another working directory has no "Data"
	// folder under its current directory at all, which is the other reason the folder used
	// to come up empty.
	const auto emitterDirectories = ResolveEmitterDirectories();

	// The pool is handed out first come, first served, so the load order has to be
	// deterministic. directory_iterator returns entries in an unspecified order, which
	// would make the truncation depend on the filesystem, so collect the paths first
	// and sort them by filename (docs/particle-emission-pool.md section 10, step 3).
	eastl::vector<std::filesystem::path> emitterPaths;
	std::filesystem::path emitterDirectory;
	for (const auto& directory : emitterDirectories) {
		eastl::vector<std::filesystem::path> found;
		try {
			for (const auto& entry : std::filesystem::directory_iterator(directory)) {
				// is_directory() and extension() only: is_regular_file() goes through an
				// API the virtual file system does not hook, so it reports the mod's
				// virtual INIs as "not a regular file" and the folder comes up empty.
				// The extension check already excludes everything that is not an INI.
				if (entry.is_directory() || entry.path().extension() != L".ini")
					continue;

				found.push_back(entry.path());
			}
		} catch (const std::filesystem::filesystem_error& e) {
			logger::warn("[GPU Particles] Emitter scan error in '{}': {}", directory.string(), e.what());
		}

		if (found.empty())
			continue;

		emitterDirectory = directory;
		emitterPaths = std::move(found);
		break;
	}

	if (emitterPaths.empty()) {
		logger::warn("[GPU Particles] Emitter folder not found (tried: {}), no emitters loaded",
			FormatCandidates(emitterDirectories));
		QueueMeshAssets();
		// Zero emitters still have a resolved quota for this capacity. The pool
		// rebuild clears the pending flag; a stale capacity must not reopen it.
		quotaCapacity = GetParticleCapacity();
		return;
	}

	std::sort(emitterPaths.begin(), emitterPaths.end(), [](const std::filesystem::path& a_lhs, const std::filesystem::path& a_rhs) {
		return a_lhs.filename().native() < a_rhs.filename().native();
	});

	for (const auto& path : emitterPaths) {
		EmitterDefinition definition;
		if (LoadEmitterIni(path, definition))
			emitters.push_back(std::move(definition));
	}

	// The attachment table is keyed by the emitter's file name, so the names have to be
	// unique. The flat scan of one folder cannot produce two files with the same name,
	// but the key is made unique here rather than assumed to be: two emitters sharing one
	// key would share one attachment, which is exactly the cross talk the panel must not
	// have.
	for (size_t index = 1; index < emitters.size(); index++) {
		std::string candidate = emitters[index].fileName;
		uint32_t suffix = 2;
		bool unique = false;
		while (!unique) {
			unique = std::none_of(emitters.begin(), emitters.begin() + static_cast<std::ptrdiff_t>(index), [&](const EmitterDefinition& a_other) {
				return a_other.fileName == candidate;
			});
			if (!unique) {
				candidate = emitters[index].fileName + "#" + std::to_string(suffix++);
			}
		}
		if (candidate != emitters[index].fileName) {
			logger::warn("[GPU Particles] Two emitters share the file name '{}'; the second one is identified as '{}' so the attachment table can tell them apart",
				emitters[index].fileName, candidate);
			emitters[index].fileName = candidate;
		}
	}

	// First come, first served: walk the emitters in load order and give each one as
	// many slots as it asked for, up to whatever the shared pool has left. An emitter
	// that cannot get its full request is truncated and logged; one that gets nothing
	// stays in the list with quota 0 so its settings still show, but is skipped by the
	// draw (docs/particle-emission-pool.md section 10, step 3).
	const uint32_t capacity = GetParticleCapacity();
	quotaCapacity = capacity;

	// Say the over-allocation out loud once, before the walk: the per emitter warnings
	// below only repeat the symptom, and reading them one at a time never tells you what
	// the INI set as a whole asks for. Either the pool has to grow or the requests have
	// to shrink (docs/particle-emission-pool.md section 6.4).
	uint64_t totalDemand = 0;
	for (const auto& emitter : emitters)
		if (emitter.renderMode != RenderMode::Ribbon || emitter.ribbon.source == GPUParticlesRibbon::SourceKind::ParticleChain)
			totalDemand += emitter.maxParticles;
	if (totalDemand > capacity) {
		logger::warn("[GPU Particles] Pool exhausted: {} emitter(s) ask for {} particle(s) in total but the pool capacity is {}; serving them first come, first served in file name order and truncating the rest",
			emitters.size(), totalDemand, capacity);
	}

	uint32_t nextSlot = 0;
	nativeContactSlots = nativeContactEmitters = 0;
	uint64_t meshMinimumReserve = (meshRuntime ? meshRuntime->ActualGpuBytes() + meshRuntime->RetainedBytes() : 0) + ParticleShadowRuntime::MeshSnapshotBytes() + MeshSharedSurfaceBytes();
	bool meshMinimumAllocated = false, opaqueMinimumAllocated = false;
	std::vector<size_t> allocationOrder;
	for (size_t index = 0; index < emitters.size(); ++index) if (emitters[index].renderMode != RenderMode::Mesh) allocationOrder.push_back(index);
	for (size_t index = 0; index < emitters.size(); ++index) if (emitters[index].renderMode == RenderMode::Mesh) allocationOrder.push_back(index);
	for (auto index : allocationOrder) {
		auto& emitter = emitters[index];
		const uint32_t requested = emitter.renderMode == RenderMode::Ribbon && emitter.ribbon.source == GPUParticlesRibbon::SourceKind::SourceHistory ? 0u : emitter.maxParticles;
		const uint32_t available = nextSlot < capacity ? capacity - nextSlot : 0u;
		emitter.slotBase = nextSlot;
		emitter.contactBase = emitter.contactInput = UINT32_MAX;
		const bool contact = emitter.contact.mode != GPUParticlesContact::Mode::Off;
		if (contact && (requested == 0 || requested > available)) {
			emitter.quota = 0;
			logger::warn("[GPUParticles Contact] '{}' rejected: requested={} pool_available={}", emitter.fileName, requested, available);
			continue;
		}
		emitter.quota = emitter.renderMode == RenderMode::Mesh && requested > available ? 0u : std::min(requested, available);
		if (emitter.renderMode == RenderMode::Mesh && emitter.quota) {
			// Main/state growth is Mesh-introduced; only Opaque owns a 64B previous-pose row.
			const bool opaque = emitter.blendMode == BlendMode::Opaque;
			const uint64_t history = opaque ? 64ull * emitter.quota + 32ull +
				(opaqueMinimumAllocated ? 0ull : 32ull * emitters.size() + 64ull + 8192ull) : 0ull;
			const uint64_t minimum = 116ull * emitter.quota + 200ull + history + (meshMinimumAllocated ? 0ull : 224ull * emitters.size() + 144ull);
			if (meshMinimumReserve > settings.MeshGpuPeakBytes || minimum > settings.MeshGpuPeakBytes - meshMinimumReserve) {
				logger::warn("[GPU Particles] Mesh '{}': minimum main/state resource peak rejected before main allocation",emitter.fileName);
				emitter.quota = 0;
			} else { meshMinimumReserve += minimum; meshMinimumAllocated = true; opaqueMinimumAllocated = opaqueMinimumAllocated || opaque; }
		}
		if (contact && emitter.quota != 0) {
			emitter.contactBase = nativeContactSlots;
			emitter.contactInput = nativeContactEmitters++;
			nativeContactSlots += emitter.quota;
		}
		nextSlot += emitter.quota;

		if (emitter.quota < requested) {
			logger::warn("[GPU Particles] Emitter '{}' asked for {} particle(s) but the pool only had {} left (ParticleCapacity {}); truncating to {}",
				emitter.name, requested, available, capacity, emitter.quota);
		}
	}

	logger::info("[GPU Particles] Loaded {} emitter(s) from '{}', occupying {} pool slot(s)", emitters.size(), emitterDirectory.string(), nextSlot);

	{
		std::vector<GPUParticlesKernel::ArchetypeSummary> summaries;
		summaries.reserve(emitters.size());
		for (const auto& emitter : emitters) {
			GPUParticlesKernel::ArchetypeSummary summary{};
			summary.name = emitter.name;
			summary.requestedQuota = emitter.maxParticles;
			summary.quantizedQuota = GPUParticlesKernel::TwoLevelSlabAllocator::QuantizeQuota(emitter.maxParticles, false);
			if (emitter.maxParticles > GPUParticlesKernel::TwoLevelSlabAllocator::kSuperblockSlots) {
				logger::warn("[GPU Particles] Emitter '{}' MaxParticles={} exceeds 4096; dynamic bindings auto-clamp to 4096 by default (set \"allowLargeQuota\": true on a binding rule to allocate contiguous Superblocks)",
					emitter.name, emitter.maxParticles);
			}
			summary.lifeMax = emitter.lifeMax;
			summary.ribbonLifetime = emitter.ribbon.lifetime;
			summary.defaultBurstCount = GPUParticlesKernel::ComputeDefaultBurstCount(emitter.burstCount, emitter.maxParticles);
			summary.needsAsyncAsset = (emitter.renderMode == RenderMode::Volume || emitter.renderMode == RenderMode::Mesh);
			if (emitter.renderMode == RenderMode::CrossBillboard) {
				summary.subpoolDemand.crossSlots = emitter.maxParticles;
				summary.desc = { GPUParticlesKernel::SidecarKind::CrossState, 32u, std::max(1u, emitter.cross.planeCount), false, true };
			} else if (emitter.renderMode == RenderMode::Ribbon) {
				summary.subpoolDemand.ribbonStreams = 1u;
				const bool isHistory = (emitter.ribbon.source == GPUParticlesRibbon::SourceKind::SourceHistory);
				summary.desc = { isHistory ? GPUParticlesKernel::SidecarKind::None : GPUParticlesKernel::SidecarKind::RibbonChain,
					isHistory ? 0u : 48u, emitter.ribbon.subdivisions, false, !isHistory };
			} else if (emitter.renderMode == RenderMode::Mesh) {
				summary.subpoolDemand.meshInstances = 1u;
				summary.desc = { GPUParticlesKernel::SidecarKind::MeshState, 48u, 1u, emitter.blendMode == BlendMode::Opaque, true };
			} else {
				summary.desc = { GPUParticlesKernel::SidecarKind::None, 0u, 1u, false, true };
			}
			if ((emitter.contact.mode != GPUParticlesContact::Mode::Off) &&
				(emitter.renderMode == RenderMode::Billboard ||
				 emitter.renderMode == RenderMode::CrossBillboard ||
				 emitter.renderMode == RenderMode::Mesh)) {
				summary.subpoolDemand.surfaceBounceSlots = emitter.maxParticles;
				summary.desc.defaultSimBackend = GPUParticlesKernel::SimBackend::CpuNativePick;
			}
			summaries.push_back(std::move(summary));
		}
		runtimeKernel.OnReloadEmitters(std::make_shared<const GPUParticlesKernel::ArchetypeRegistry>(std::move(summaries)));
		if (a_reloadAssets)
			LoadBindings();
		else
			ValidateContactBindingFeasibility();
	}

	// Re-resolve the panel's node attachments against the definitions that were just built.
	// LoadEmitters() reconstructs every definition (capacity change, Reload Emitters, settings
	// reload), so without this an attached emitter would silently fall back to the INI/player
	// source the first time the pool was resized.
	ApplyAttachments();

	// Assets are resolved after the definitions exist. Both resolves walk the whole list:
	// every emitter owns its own texture and its own shape, there is no "first emitter
	// supplies the texture" rule anywhere in the feature.
	LoadEmitterTextures();
	LoadMaterialTextures();
	LoadPointClouds();
	QueueMeshAssets();
}

std::string GPUParticles::NormalizeAssetPath(const std::string& a_path)
{
	std::string key = a_path;
	std::transform(key.begin(), key.end(), key.begin(), [](unsigned char a_character) {
		return static_cast<char>(std::tolower(a_character));
	});
	std::replace(key.begin(), key.end(), '/', '\\');

	const auto first = key.find_first_not_of(" \t\r\n");
	if (first == std::string::npos)
		return {};
	const auto lastNonWhitespace = key.find_last_not_of(" \t\r\n");
	return key.substr(first, lastNonWhitespace - first + 1);
}

std::vector<std::filesystem::path> GPUParticles::ResolveAssetCandidates(const std::string& a_reference, const std::filesystem::path& a_iniFolder) const
{
	std::vector<std::filesystem::path> candidates;
	if (a_reference.empty()) {
		return candidates;
	}

	const std::filesystem::path reference = ToWidePath(a_reference);

	// An absolute path is the author pointing at a file on disk, so it is used as it is.
	if (reference.is_absolute()) {
		candidates.push_back(reference);
		return candidates;
	}

	const std::filesystem::path relative = StripDataPrefix(reference);
	if (relative.empty()) {
		return candidates;
	}

	// A path that walks out of its folder is refused outright. These strings come out of a
	// user editable INI, so the traversal check is part of reading them, not an extra.
	if (ContainsParentTraversal(relative)) {
		logger::warn("[GPU Particles] Asset path '{}' tries to leave its folder and was refused", a_reference);
		return candidates;
	}

	// 1. The game's own Data folder, taken from the running executable rather than from the
	//    current working directory. The process can be started from anywhere - a launcher, a
	//    shortcut with its own working directory - and a relative path then points at the
	//    wrong tree, which is how a texture ends up "not found" while the file is sitting
	//    right there in Data.
	candidates.push_back(Util::PathHelpers::GetDataPath() / relative);

	// 2. The same file addressed the way Community Shaders addresses its own assets
	//    ("Data\\Shaders\\...", relative to the game root). Kept as a second candidate
	//    because it is the form that keeps working when the Data folder of the installation
	//    is virtualised and the physical one does not hold the mod's files.
	candidates.push_back(std::filesystem::path(L"Data") / relative);

	// 3. Next to the INI that named it, so an emitter folder that ships its own art does
	//    not need a path that reaches out of it.
	if (!a_iniFolder.empty()) {
		candidates.push_back(a_iniFolder / relative);
	}

	return candidates;
}

std::vector<std::filesystem::path> GPUParticles::ResolveEmitterDirectories() const
{
	// The emitter folder lives under Data, so the same two forms as the asset paths apply:
	// the game's own Data folder, and the game root relative form. The "Data\" component
	// is stripped off the constant first - leaving it in would produce
	// "<game>\Data\Data\SKSE\..." and "Data\Data\SKSE\...", neither of which exists.
	const std::filesystem::path relative = StripDataPrefix(std::filesystem::path(kEmitterDirectory));

	return {
		Util::PathHelpers::GetDataPath() / relative,
		std::filesystem::path(L"Data") / relative
	};
}

void GPUParticles::InvalidateParticleProbes()
{
	for (auto& definition : emitters) {
		definition.probeParticleValid = false;
		definition.probeAliveInWindow = 0;
	}
}

void GPUParticles::ClearEmitterTextures()
{
	for (auto& pool : materialTextureArrays) pool = nullptr;
	meshShadowOpticalDepthArray = nullptr;
	for (auto& emitter : emitters) emitter.materialTextureIndices.fill(kNoTexture);
	for (auto& emitter : emitters) {
		emitter.textureIndex = kNoTexture;
	}
	emitterTextures.clear();
	textureIndexByPath.clear();
	emitterTextureArray = nullptr;
}

void GPUParticles::LoadMaterialTextures()
{
	for (auto& pool : materialTextureArrays) pool = nullptr;
	meshShadowOpticalDepthArray = nullptr;
	for (auto& emitter : emitters) emitter.materialTextureIndices.fill(kNoTexture);
	auto* context = globals::d3d::context;
	if (!globals::d3d::device || !context)
		return;

	for (size_t pass = 0; pass <= materialTextureArrays.size(); ++pass) {
		const bool meshShadow = pass == materialTextureArrays.size();
		const size_t usage = meshShadow ? 2u : pass;
		auto& output = meshShadow ? meshShadowOpticalDepthArray : materialTextureArrays[usage];
		const char* field = GPUParticlesMaterial::TextureKeys[usage];
		const bool scalar = usage == 1 || usage == 2;
		struct Source
		{
			std::string key;
			std::string path;
			DirectX::ScratchImage image;
			std::vector<size_t> owners;
		};
		std::vector<Source> sources;
		size_t width = 1, height = 1;
		try {
			for (size_t index = 0; index < emitters.size(); ++index) {
				const auto& emitter = emitters[index];
				// Admit Mesh shadow-only slices after the four legacy arrays, without
				// changing their dimensions, slot order, or failure/constant fallbacks.
				if ((emitter.renderMode == RenderMode::Mesh) != meshShadow ||
					(meshShadow && (!emitter.castShadows || emitter.blendMode == BlendMode::Opaque))) continue;
				// Rebinding opacity separates old RGB from its old alpha: decode original RGB,
				// rather than recovering already-lost transparent texels from the prepared sprite.
				const std::string& path = GPUParticlesMaterial::TexturePath(emitter.material, usage, emitter.texturePath);
				if (path.empty())
					continue;
				const auto fallback = [&](const char* reason) {
					logger::warn("[GPU Particles] Emitter '{}' [Material] {} '{}' failed ({}); using the material input fallback", emitter.fileName, field, path, reason);
				};
				if (!GPUParticlesMaterial::SafeTexturePath(path)) {
					fallback("parent traversal");
					continue;
				}
				DirectX::TexMetadata metadata{};
				std::filesystem::path resolved;
				for (const auto& candidate : ResolveAssetCandidates(path, emitter.iniFolder)) {
					if (SUCCEEDED(DirectX::GetMetadataFromDDSFile(candidate.c_str(), DirectX::DDS_FLAGS_NONE, metadata))) {
						resolved = candidate;
						break;
					}
				}
				if (resolved.empty()) {
					fallback("missing or malformed DDS");
					continue;
				}
				if (!GPUParticlesMaterial::ValidMetadata(metadata)) {
					fallback("not a supported plain 2D DDS or dimensions exceed D3D11 limits");
					continue;
				}
				if (!GPUParticlesMaterial::NormalizedFormat(metadata.format)) {
					fallback("requires normalized 0..1 DDS channels; float/signed/integer data is not clipped");
					continue;
				}
				if (scalar && DirectX::IsSRGB(metadata.format)) {
					fallback("scalar DDS must not be sRGB");
					continue;
				}
				const auto key = NormalizeAssetPath(resolved.lexically_normal().string());
				auto found = std::find_if(sources.begin(), sources.end(), [&](const Source& source) { return source.key == key; });
				if (found != sources.end()) {
					found->owners.push_back(index);
					continue;
				}
				const size_t nextWidth = std::max(width, metadata.width), nextHeight = std::max(height, metadata.height);
				if (!GPUParticlesMaterial::ValidAllocation(nextWidth, nextHeight, sources.size() + 1)) {
					fallback("texture pool exceeds D3D11 resource limits");
					continue;
				}
				Source source;
				source.key = key;
				source.path = path;
				source.owners.push_back(index);
				if (FAILED(DirectX::LoadFromDDSFile(resolved.c_str(), DirectX::DDS_FLAGS_NONE, &metadata, source.image)) ||
					!GPUParticlesMaterial::ValidMetadata(metadata) || !GPUParticlesMaterial::NormalizedFormat(metadata.format) || (scalar && DirectX::IsSRGB(metadata.format))) {
					fallback("DDS decode or metadata validation");
					continue;
				}
				width = std::max(width, metadata.width);
				height = std::max(height, metadata.height);
				sources.push_back(std::move(source));
			}
			if (sources.empty())
				continue;
			if (!GPUParticlesMaterial::ValidAllocation(width, height, sources.size()))
				throw std::runtime_error("material array byte size exceeds hardware limit");
			struct Prepared
			{
				DirectX::ScratchImage image;
				std::vector<size_t> owners;
			};
			std::vector<Prepared> prepared;
			for (auto& source : sources) {
				Prepared item;
				if (FAILED(GPUParticlesMaterial::PrepareTexture(source.image.GetImages()[0], scalar, width, height, item.image))) {
					logger::warn("[GPU Particles] [Material] {} '{}' preparation failed; using the material input fallback", field, source.path);
					continue;
				}
				item.owners = std::move(source.owners);
				prepared.push_back(std::move(item));
			}
			if (prepared.empty())
				continue;
			D3D11_TEXTURE2D_DESC desc{};
			desc.Width = static_cast<UINT>(width);
			desc.Height = static_cast<UINT>(height);
			desc.MipLevels = static_cast<UINT>(prepared.front().image.GetImageCount());
			desc.ArraySize = static_cast<UINT>(prepared.size());
			desc.Format = scalar ? DXGI_FORMAT_R8G8B8A8_UNORM : DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
			desc.SampleDesc.Count = 1;
			desc.Usage = D3D11_USAGE_DEFAULT;
			desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
			const std::string resourceName = std::string(meshShadow ? "GPUParticles::MeshShadow::" : "GPUParticles::Material::") + field;
			auto pool = eastl::make_unique<Texture2D>(desc, resourceName.c_str());
			D3D11_SHADER_RESOURCE_VIEW_DESC view{};
			view.Format = desc.Format;
			view.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2DARRAY;
			view.Texture2DArray.MipLevels = desc.MipLevels;
			view.Texture2DArray.ArraySize = desc.ArraySize;
			pool->CreateSRV(view);
			for (UINT slice = 0; slice < desc.ArraySize; ++slice) {
				for (UINT mip = 0; mip < desc.MipLevels; ++mip) {
					const auto& image = prepared[slice].image.GetImages()[mip];
					if (image.rowPitch > UINT32_MAX)
						throw std::runtime_error("material row pitch overflow");
					context->UpdateSubresource(pool->resource.get(), D3D11CalcSubresource(mip, slice, desc.MipLevels), nullptr, image.pixels, static_cast<UINT>(image.rowPitch), 0);
				}
			}
			output = std::move(pool);
			for (UINT slice = 0; slice < desc.ArraySize; ++slice)
				for (size_t owner : prepared[slice].owners) emitters[owner].materialTextureIndices[usage] = slice;
			logger::info("[GPU Particles] [Material] {}{} pool loaded: {} slices, {}x{}, {} mip levels", meshShadow ? "Mesh shadow " : "", field, desc.ArraySize, desc.Width, desc.Height, desc.MipLevels);
		} catch (const std::exception& error) {
			output = nullptr;
			for (auto& emitter : emitters)
				if ((emitter.renderMode == RenderMode::Mesh) == meshShadow) emitter.materialTextureIndices[usage] = kNoTexture;
			logger::warn("[GPU Particles] [Material] {}{} pool failed ({}); using the material input fallback", meshShadow ? "Mesh shadow " : "", field, error.what());
		}
	}
}

void GPUParticles::LoadEmitterTextures()
{
	auto* device = globals::d3d::device;
	auto* context = globals::d3d::context;
	if (!device || !context)
		return;

	// The slice numbers are positions in the array, so a stale index would point at
	// somebody else's sprite: everything is rebuilt from scratch.
	for (auto& emitter : emitters) {
		emitter.textureIndex = kNoTexture;
	}
	emitterTextures.clear();
	textureIndexByPath.clear();
	emitterTextureArray = nullptr;

	// One entry per distinct file, in the order the emitters name them.
	struct RawSprite
	{
		std::string key;
		std::filesystem::path file;
		std::string displayPath;
		DirectX::ScratchImage image;
	};
	std::vector<RawSprite> raw;
	std::vector<std::string> seen;

	for (const auto& emitter : emitters) {
		if (emitter.renderMode == RenderMode::Mesh) continue;
		if (emitter.texturePath.empty())
			continue;

		const std::string key = NormalizeAssetPath(emitter.texturePath);
		if (std::find(seen.begin(), seen.end(), key) != seen.end())
			continue;
		seen.push_back(key);

		// Every place the file may live is tried in turn, and the one that worked is
		// named in the log. A missing file is not an error: the pixel shader keeps
		// using the procedural sprite as long as this emitter's textureIndex stays
		// kNoTexture.
		const auto candidates = ResolveAssetCandidates(emitter.texturePath, emitter.iniFolder);

		DirectX::ScratchImage dds;
		DirectX::TexMetadata metadata{};
		std::filesystem::path resolved;
		bool opened = false;
		for (const auto& candidate : candidates) {
			if (FAILED(DirectX::LoadFromDDSFile(candidate.wstring().c_str(), DirectX::DDS_FLAGS_NONE, &metadata, dds)))
				continue;
			resolved = candidate;
			opened = true;
			break;
		}

		if (!opened) {
			logger::warn("[GPU Particles] Could not load texture '{}' for emitter '{}'; tried: {}. Using the procedural sprite instead",
				emitter.texturePath, emitter.name, FormatCandidates(candidates));
			continue;
		}

		// Only a plain 2D image can be a sprite. A cube map or a 2D array holds
		// several images behind one file, and which one the emitter means is not
		// something the INI can say.
		if (metadata.dimension != DirectX::TEX_DIMENSION_TEXTURE2D || metadata.arraySize > 1) {
			logger::warn("[GPU Particles] Texture '{}' for emitter '{}' is not a plain 2D image; using the procedural sprite instead",
				emitter.texturePath, emitter.name);
			continue;
		}

		raw.push_back(RawSprite{ key, resolved, emitter.texturePath, std::move(dds) });
	}

	// No sprite at all is not an error: every emitter falls back to the procedural
	// sprite, and the array still holds one transparent pixel so the pixel shader
	// always has a valid view to bind. This is also the only way out of the code
	// below, which reads the first sprite to learn the array's format - an empty
	// list has no first sprite, and taking one anyway is an access violation.
	if (raw.empty()) {
		CreatePlaceholderTextureArray();
		return;
	}

	// The array's format and size. Every slice of a texture array has to have both,
	// so the sprites are normalised: the array takes the colour space of the first
	// sprite and the largest width and height among them.
	const DXGI_FORMAT arrayFormat = DirectX::IsSRGB(raw.front().image.GetMetadata().format)
		? DXGI_FORMAT_R8G8B8A8_UNORM_SRGB
		: DXGI_FORMAT_R8G8B8A8_UNORM;

	size_t arrayWidth = 0;
	size_t arrayHeight = 0;
	for (const auto& sprite : raw) {
		const DirectX::Image& base = sprite.image.GetImages()[0];
		arrayWidth = std::max(arrayWidth, static_cast<size_t>(base.width));
		arrayHeight = std::max(arrayHeight, static_cast<size_t>(base.height));
	}

	// The array's dimensions have their own limit. The check comes before anything is
	// allocated: a sprite that is too large would otherwise be resampled and given a
	// mip chain first and only then be found to be unusable.
	if (arrayWidth > D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION || arrayHeight > D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION) {
		logger::error("[GPU Particles] The emitter sprites are {}x{}, which is larger than the {}x{} a texture array can hold; every emitter draws the procedural sprite",
			arrayWidth, arrayHeight, D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION, D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION);
		CreatePlaceholderTextureArray();
		return;
	}

	// The array holds ONE slice per sprite: the premultiplied representation, which every
	// blend mode reads (docs/issues/blending-modes.md). The hardware's limit is on the slice
	// count, so the sprites beyond it fall back to the procedural sprite.
	const size_t maxSprites = D3D11_REQ_TEXTURE2D_ARRAY_AXIS_DIMENSION;

	// Decode, resample and build the mip chain of every sprite. A sprite that cannot
	// be normalised - a different colour space, a format that has no 8 bit RGBA form -
	// stays out of the array and falls back to the procedural sprite.
	struct PreparedSprite
	{
		std::string key;
		std::filesystem::path file;
		std::string displayPath;
		DirectX::ScratchImage mips; // the premultiplied representation, with its mip chain
	};
	std::vector<PreparedSprite> prepared;
	size_t overLimit = 0;

	for (auto& sprite : raw) {
		const DirectX::Image& base = sprite.image.GetImages()[0];

		// The array's limit is reached before the sprite is prepared: a sprite that
		// does not fit does not get resampled and does not get a mip chain.
		if (prepared.size() >= maxSprites) {
			++overLimit;
			continue;
		}

		// A sprite whose colour space disagrees with the array's cannot go into it:
		// the array has one format and the sRGB flag is part of it. Converting the
		// sprite would change how it reads, so it is refused instead.
		const bool spriteIsSRGB = DirectX::IsSRGB(base.format);
		if (spriteIsSRGB != (arrayFormat == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB)) {
			logger::warn("[GPU Particles] Texture '{}' uses a different colour space than '{}'; using the procedural sprite instead",
				sprite.displayPath, raw.front().displayPath);
			continue;
		}

		PreparedSprite entry;
		entry.key = sprite.key;
		entry.file = sprite.file;
		entry.displayPath = sprite.displayPath;
		if (FAILED(GPUParticlesSpritePrep::PrepareSprite(base, arrayFormat, arrayWidth, arrayHeight, entry.mips))) {
			// The source format is in the message: a file the loader cannot decode is
			// dropped here, and without the format the log does not say why.
			logger::warn("[GPU Particles] Texture '{}' (source format {}) could not be prepared for the texture array; using the procedural sprite instead",
				sprite.displayPath, static_cast<int>(base.format));
			continue;
		}
		prepared.push_back(std::move(entry));
	}

	if (overLimit > 0) {
		logger::warn("[GPU Particles] {} emitter sprite(s) exceed the {} a texture array can hold (one slice each); the extra ones use the procedural sprite",
			overLimit, maxSprites);
	}

	if (prepared.empty()) {
		// No emitter has a usable sprite. The array still exists - one transparent
		// pixel in it - so the pixel shader always has a valid view to bind, and the
		// branch on the slice number keeps it from ever being sampled.
		CreatePlaceholderTextureArray();
		return;
	}

	// The mip chain length. Every sprite was resampled to the same size, so they all
	// have the same chain; the shortest one wins if that ever stops being true.
	size_t mipLevels = prepared.front().mips.GetImageCount();
	for (const auto& sprite : prepared) {
		mipLevels = std::min(mipLevels, sprite.mips.GetImageCount());
	}
	mipLevels = std::max<size_t>(mipLevels, 1);

	D3D11_TEXTURE2D_DESC desc{};
	desc.Width = static_cast<UINT>(arrayWidth);
	desc.Height = static_cast<UINT>(arrayHeight);
	desc.MipLevels = static_cast<UINT>(mipLevels);
	desc.ArraySize = static_cast<UINT>(prepared.size());
	desc.Format = arrayFormat;
	desc.SampleDesc.Count = 1;
	desc.Usage = D3D11_USAGE_DEFAULT;
	desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;

	try {
		emitterTextureArray = eastl::make_unique<Texture2D>(desc, "GPUParticles::EmitterTextureArray");
	} catch (const std::exception& e) {
		logger::error("[GPU Particles] The emitter texture array could not be created ({}); every emitter draws the procedural sprite", e.what());
		return;
	}

	D3D11_SHADER_RESOURCE_VIEW_DESC srvDesc{};
	srvDesc.Format = arrayFormat;
	srvDesc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2DARRAY;
	srvDesc.Texture2DArray.MostDetailedMip = 0;
	srvDesc.Texture2DArray.MipLevels = desc.MipLevels;
	srvDesc.Texture2DArray.ArraySize = desc.ArraySize;
	emitterTextureArray->CreateSRV(srvDesc);

	// The slices go in one mip level at a time: UpdateSubresource picks the slice
	// through the subresource index, which is the mip level plus the slice number
	// times the number of mip levels (D3D11CalcSubresource). CopySubresourceRegion
	// cannot do this - it writes the first slice and leaves the rest empty, which
	// was measured rather than assumed.
	for (uint32_t slice = 0; slice < prepared.size(); ++slice) {
		// The premultiplied representation, one slice per sprite. The pixel shader reads
		// exactly this slice, whatever blend state the sprite is drawn with.
		const DirectX::Image* images = prepared[slice].mips.GetImages();
		for (uint32_t mip = 0; mip < mipLevels; ++mip) {
			const UINT subresource = D3D11CalcSubresource(mip, slice, desc.MipLevels);
			context->UpdateSubresource(emitterTextureArray->resource.get(), subresource, nullptr,
				images[mip].pixels, static_cast<UINT>(images[mip].rowPitch), 0);
		}
	}

	for (auto& sprite : prepared) {
		EmitterTexture entry;
		entry.path = sprite.key;
		const uint32_t index = static_cast<uint32_t>(emitterTextures.size());
		emitterTextures.push_back(std::move(entry));
		textureIndexByPath.emplace(sprite.key, index);

		logger::info("[GPU Particles] Emitter texture '{}' loaded from '{}' as sprite {} (slice {}) of the {}x{} texture array",
			sprite.displayPath, sprite.file.string(), index, index, desc.Width, desc.Height);
	}

	// Every emitter that names one of the files gets that file's slice.
	for (auto& emitter : emitters) {
		if (emitter.texturePath.empty())
			continue;
		const auto found = textureIndexByPath.find(NormalizeAssetPath(emitter.texturePath));
		if (found == textureIndexByPath.end())
			continue;
		emitter.textureIndex = found->second;
	}

	logger::info("[GPU Particles] Loaded {} emitter sprite(s) into a {}x{} texture array with {} mip level(s) (one premultiplied slice per sprite)",
		prepared.size(), desc.Width, desc.Height, desc.MipLevels);
}

/**
 * @brief Builds the one transparent pixel the array holds when no sprite is usable.
 * @details The pixel shader samples the array on every fragment, so the array has to
 * exist even when every emitter fell back to the procedural sprite. The slice number
 * of such an emitter is kNoTexture and the shader branches on it before it samples, so
 * the placeholder is never read - it only has to be a valid resource.
 */
void GPUParticles::CreatePlaceholderTextureArray()
{
	auto* context = globals::d3d::context;
	if (!context)
		return;

	D3D11_TEXTURE2D_DESC desc{};
	desc.Width = 1;
	desc.Height = 1;
	desc.MipLevels = 1;
	desc.ArraySize = 1;
	desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
	desc.SampleDesc.Count = 1;
	desc.Usage = D3D11_USAGE_DEFAULT;
	desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;

	try {
		emitterTextureArray = eastl::make_unique<Texture2D>(desc, "GPUParticles::EmitterTextureArray");
	} catch (const std::exception& e) {
		logger::error("[GPU Particles] The emitter texture array could not be created ({}); every emitter draws the procedural sprite", e.what());
		emitterTextureArray = nullptr;
		return;
	}

	D3D11_SHADER_RESOURCE_VIEW_DESC srvDesc{};
	srvDesc.Format = desc.Format;
	srvDesc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2DARRAY;
	srvDesc.Texture2DArray.MostDetailedMip = 0;
	srvDesc.Texture2DArray.MipLevels = 1;
	srvDesc.Texture2DArray.ArraySize = 1;
	emitterTextureArray->CreateSRV(srvDesc);

	const uint32_t transparent = 0u;
	context->UpdateSubresource(emitterTextureArray->resource.get(), 0, nullptr, &transparent, sizeof(transparent), 0);
}

void GPUParticles::ClearPointClouds()
{
	for (auto& emitter : emitters) {
		emitter.shape.pointCloud = nullptr;
		emitter.shape.pointCount = 0;
		emitter.shape.contactPoints = {};
	}
	pointClouds.clear();
}

void GPUParticles::LoadPointClouds()
{
	std::set<std::string> contactClouds;
	uint32_t contactPointsAvailable = 1'000'000u;
	if (nativeContactSlots != 0 || settings.DynamicSurfaceBounceSlots > 0u) {
		for (const auto& emitter : emitters)
			if (emitter.contact.mode != GPUParticlesContact::Mode::Off && emitter.shape.type == ShapeType::PointCloud)
				contactClouds.insert(NormalizeAssetPath(emitter.shape.cloudPath));
		for (const auto& [key, asset] : pointClouds)
			contactPointsAvailable -= std::min(contactPointsAvailable, static_cast<uint32_t>(asset.contactPoints.size()));
	}
	for (auto& emitter : emitters) {
		emitter.shape.pointCloud = nullptr;
		emitter.shape.pointCount = 0;
		emitter.shape.contactPoints = {};

		if (emitter.shape.type != ShapeType::PointCloud || emitter.shape.cloudPath.empty())
			continue;

		const std::string key = NormalizeAssetPath(emitter.shape.cloudPath);
		auto existing = pointClouds.find(key);
		if (existing == pointClouds.end()) {
			PointCloudAsset asset;
			auto* contactOut = contactClouds.contains(key) ? &asset.contactPoints : nullptr;
			if (!LoadPointCloudFile(emitter.shape.cloudPath, emitter.iniFolder, asset.count, asset.buffer, contactOut, contactPointsAvailable)) {
				logger::warn("[GPU Particles] Emitter '{}': point cloud '{}' could not be loaded; falling back to a sphere",
					emitter.name, emitter.shape.cloudPath);
				// The shape becomes a sphere, not just the point count. A PointCloud whose
				// cloud is missing would otherwise keep its type and the shader's point
				// cloud sampler would answer the surface branch with a sphere VOLUME
				// sample too - so the emitter would ignore its own mode and SurfaceBias
				// would have nothing to switch between.
				emitter.shape.type = ShapeType::Sphere;
				continue;
			}
			contactPointsAvailable -= static_cast<uint32_t>(asset.contactPoints.size());
			existing = pointClouds.emplace(key, std::move(asset)).first;
		} else if (contactClouds.contains(key) && existing->second.contactPoints.empty() && existing->second.count <= contactPointsAvailable) {
			// A capacity change can admit a previously rejected contact emitter. Re-read only
			// its bounded CPU points; never recreate the preserved GPU buffer on this branch.
			auto& asset = existing->second;
			if (LoadPointCloudFile(emitter.shape.cloudPath, emitter.iniFolder, asset.count, asset.buffer,
				&asset.contactPoints, contactPointsAvailable, true)) contactPointsAvailable -= static_cast<uint32_t>(asset.contactPoints.size());
		}

		emitter.shape.pointCloud = existing->second.buffer.get();
		emitter.shape.pointCount = existing->second.count;
		if (emitter.contact.mode != GPUParticlesContact::Mode::Off && emitter.shape.type == ShapeType::PointCloud) {
			emitter.shape.contactPoints = existing->second.contactPoints;
			if (emitter.shape.contactPoints.empty())
				logger::warn("[GPUParticles Contact] '{}' unavailable: PointCloud CPU mirror not admitted", emitter.fileName);
		}
	}
}

bool GPUParticles::LoadPointCloudFile(const std::string& a_relativePath, const std::filesystem::path& a_iniFolder, uint32_t& a_countOut, eastl::unique_ptr<Buffer>& a_bufferOut,
	std::vector<GPUParticlesContact::Vec3>* a_contactOut, uint32_t a_contactAvailable, bool a_contactOnly)
{
	auto* device = globals::d3d::device;
	if (!device && !a_contactOnly)
		return false;

	// The same candidates as the textures: the game's Data folder, the game root relative
	// form, and the folder of the INI that named the file. The first one that opens is the
	// one that is read, and the path that worked is in the log line below.
	const auto candidates = ResolveAssetCandidates(a_relativePath, a_iniFolder);

	std::ifstream file;
	std::filesystem::path resolved;
	for (const auto& candidate : candidates) {
		std::ifstream candidateFile(candidate, std::ios::binary);
		if (!candidateFile) {
			continue;
		}
		file = std::move(candidateFile);
		resolved = candidate;
		break;
	}

	if (!file) {
		logger::warn("[GPU Particles] Point cloud '{}' could not be opened; tried: {}", a_relativePath, FormatCandidates(candidates));
		return false;
	}

	// One million entries is 12 MiB, which is already far more than a particle pool can
	// show; beyond that a cloud is almost certainly an export mistake, so it is
	// truncated and reported rather than allowed to consume arbitrary VRAM.
	constexpr uint32_t kMaxPointCloudPoints = 1'000'000u;
	std::vector<float3> points;
	points.reserve(4096);

	std::string line;
	uint32_t lineNumber = 0;
	while (std::getline(file, line)) {
		++lineNumber;
		const auto first = line.find_first_not_of(" \t\r\n");
		if (first == std::string::npos || line[first] == '#' || line[first] == ';')
			continue;

		// Comma or whitespace separated: the writers that produce these files are as
		// likely to be a spreadsheet export as a hand written list, and neither format
		// costs anything to accept here. sscanf keeps a million line cloud from spending
		// seconds in per-line stream construction.
		std::string normalized = line;
		std::replace(normalized.begin(), normalized.end(), ',', ' ');
		float x = 0.0f;
		float y = 0.0f;
		float z = 0.0f;
		if (std::sscanf(normalized.c_str(), "%f %f %f", &x, &y, &z) != 3) {
			logger::warn("[GPU Particles] Point cloud '{}' line {} is not 'x,y,z'; skipped", a_relativePath, lineNumber);
			continue;
		}

		points.push_back(float3(x, y, z));
		if (points.size() >= kMaxPointCloudPoints) {
			logger::warn("[GPU Particles] Point cloud '{}' exceeds {} points; truncating", a_relativePath, kMaxPointCloudPoints);
			break;
		}
	}

	if (points.empty()) {
		logger::warn("[GPU Particles] Point cloud '{}' contains no points", a_relativePath);
		return false;
	}

	const auto buildMirror = [&]() -> bool {
		if (!a_contactOut || points.size() > a_contactAvailable) return false;
		try {
			std::vector<GPUParticlesContact::Vec3> mirror;
			mirror.reserve(points.size());
			for (const auto& point : points) mirror.push_back(GPUParticlesContact::ToContact(point));
			a_contactOut->swap(mirror);
			return true;
		} catch (const std::bad_alloc&) { return false; }
	};
	if (a_contactOnly) return points.size() == a_countOut && buildMirror();

	D3D11_BUFFER_DESC desc{};
	desc.Usage = D3D11_USAGE_IMMUTABLE;
	desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
	desc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
	desc.StructureByteStride = sizeof(float3);
	desc.ByteWidth = static_cast<UINT>(sizeof(float3) * points.size());

	D3D11_SUBRESOURCE_DATA initialData{};
	initialData.pSysMem = points.data();

	auto buffer = eastl::make_unique<Buffer>(desc, &initialData, "GPUParticles::PointCloud");

	D3D11_SHADER_RESOURCE_VIEW_DESC srvDesc{};
	srvDesc.Format = DXGI_FORMAT_UNKNOWN;
	srvDesc.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
	srvDesc.Buffer.FirstElement = 0;
	srvDesc.Buffer.NumElements = static_cast<UINT>(points.size());
	buffer->CreateSRV(srvDesc);

	if (a_contactOut) (void)buildMirror();
	a_countOut = static_cast<uint32_t>(points.size());
	a_bufferOut = std::move(buffer);

	logger::info("[GPU Particles] Point cloud '{}' loaded ({} point(s)) from '{}'", a_relativePath, a_countOut, resolved.string());
	return true;
}

/**
 * @brief Records one manual burst on every emitter carrying this [Emitter] Name.
 * @details The event driven half of burst mode, see docs/particle-emission-pool.md
 * section 7.4. Matched against the definition name rather than the file, because that is
 * the identity the INI itself declares (and the panel shows). A name that matches nothing is
 * not an error: callers fire these from game events that may not have a matching emitter
 * loaded, so the return value is how a caller can tell the two apart.
 */
uint32_t GPUParticles::TriggerBurstByName(const std::string& a_name)
{
	uint32_t triggered = 0;
	for (auto& emitter : emitters) {
		if (emitter.name == a_name) {
			emitter.pendingManualBursts++;
			triggered++;
		}
	}

	return triggered;
}

/** @brief Records one manual burst on the emitter at a_index in load order. */
uint32_t GPUParticles::TriggerBurstByIndex(size_t a_index)
{
	if (a_index >= emitters.size())
		return 0;

	emitters[a_index].pendingManualBursts++;
	return 1;
}

/**
 * @brief Records one manual burst on every loaded emitter.
 * @details What the settings panel's "Trigger All Burst Sources" button calls, so every
 * emitter that has a burst count can be checked from one click.
 */
uint32_t GPUParticles::TriggerAllBursts()
{
	for (auto& emitter : emitters)
		emitter.pendingManualBursts++;

	return static_cast<uint32_t>(emitters.size());
}

bool GPUParticles::LoadEmitterIni(const std::filesystem::path& a_path, EmitterDefinition& a_definition)
{
	CSimpleIniA ini;
	ini.SetUnicode();
	if (ini.LoadFile(a_path.c_str()) < 0) {
		logger::warn("[GPU Particles] Could not read emitter '{}'", a_path.string());
		return false;
	}

	EmitterDefinition parsed;
	const std::string fileName = a_path.stem().string();
	parsed.name = GetIniString(ini, "Emitter", "Name", fileName.c_str());
	// The file name is kept as well as the display name: the settings panel lists the
	// emitters by name, and the shipped default.ini gives every copy the same one, so
	// without this four emitters read as four identical rows.
	parsed.fileName = a_path.filename().string();
	// The folder the INI lives in, kept so an asset reference can fall back to "next to
	// this INI" when it names something that is not under the game's Data folder.
	parsed.iniFolder = a_path.parent_path();
	parsed.material = GPUParticlesMaterial::Parse(
		[&](const char* key) { return ini.GetValue("Material", key); },
		[&](const char* key) { logger::warn("[GPU Particles] Emitter '{}' invalid [Material] {}; using this field's default", parsed.fileName, key); });
	GPUParticlesMaterial::Adapt(parsed.material, ini.GetValue("Appearance", "Emissive"),
		GPUParticlesMaterial::HasColorCurve([&](const char* key) { return ini.GetValue("Appearance", key); }),
		[&](const char* key) { logger::warn("[GPU Particles] Emitter '{}' invalid {}; using default", parsed.fileName, key); });
	parsed.texturePath = GetIniString(ini, "Emitter", "Texture", "");

	// BlendMode / RenderMode / [Shape] Type are keys the shipped INI documents and this
	// parser used to drop on the floor without a word, so an author who changed one saw
	// no effect and no reason why (docs/particle-emission-pool.md section 14.2). They are
	// parsed properly now, and every value that is still unimplemented is reported once.
	const std::string blendMode = GetIniString(ini, "Emitter", "BlendMode", "Additive");
	if (EqualsIgnoreCase(blendMode, "Additive")) {
		parsed.blendMode = BlendMode::Additive;
	} else if (EqualsIgnoreCase(blendMode, "Alpha") || EqualsIgnoreCase(blendMode, "Premultiplied") || EqualsIgnoreCase(blendMode, "Premult")) {
		parsed.blendMode = BlendMode::Alpha;
	} else if (EqualsIgnoreCase(blendMode, "Opaque")) {
		parsed.blendMode = BlendMode::Opaque;
	} else {
		WarnUnimplementedValue(parsed.name, "Emitter", "BlendMode", blendMode, "Additive");
		parsed.blendMode = BlendMode::Additive;
	}
	parsed.additivity = (parsed.blendMode == BlendMode::Additive) ? 1.0f : 0.0f;
	if (parsed.blendMode != BlendMode::Opaque) {
		if (const char* addRaw = ini.GetValue("Appearance", "Additivity", nullptr); addRaw && addRaw[0] != '\0') {
			parsed.additivity = std::clamp(GetIniFloat(ini, "Appearance", "Additivity", parsed.additivity), 0.0f, 1.0f);
		}
	}

	const std::string renderMode = GetIniString(ini, "Emitter", "RenderMode", "Billboard");
	parsed.renderMode = EqualsIgnoreCase(renderMode, "Mesh") ? RenderMode::Mesh : EqualsIgnoreCase(renderMode, "Ribbon") ? RenderMode::Ribbon : EqualsIgnoreCase(renderMode, "Volume") ? RenderMode::Volume : EqualsIgnoreCase(renderMode, "CrossBillboard") ? RenderMode::CrossBillboard : RenderMode::Billboard;
	if (parsed.blendMode == BlendMode::Opaque && parsed.renderMode != RenderMode::Mesh) {
		logger::warn("[GPU Particles] Emitter '{}': BlendMode=Opaque requires RenderMode=Mesh; definition rejected", parsed.fileName);
		return false;
	}
	if (parsed.renderMode == RenderMode::Mesh) {
		auto warning = [&](const char* section, const char* key, const std::string& message) {
			logger::warn("[GPU Particles] Mesh '{}': [{}] {}: {}", parsed.fileName, section, key, message);
		};
		parsed.mesh = GPUParticlesMesh::Parse([&](const char* section, const char* key) { return ini.GetValue(section, key); }, warning);
		if (!parsed.mesh.valid || !GPUParticlesMesh::Paths::SafeRelative(parsed.mesh.asset)) return false;
		const auto surfaceMask = [&](const char* section) {
			uint32_t mask = 0;
			const char* keys[]{"Metallic","Roughness","Occlusion","NormalTexture","MetallicTexture","RoughnessTexture","OcclusionTexture","MetallicChannel","RoughnessChannel","OcclusionChannel"};
			for (uint32_t bit = 0; bit < std::size(keys); ++bit) if (ini.GetValue(section, keys[bit])) mask |= 1u << bit;
			return mask;
		};
		parsed.meshSurfaceAuthored[""] = surfaceMask("MeshMaterial");
		const auto readMaterial = [&](const char* section, const GPUParticlesMesh::Surface& surface) -> GPUParticlesMesh::Asset::Result<GPUParticlesMesh::Asset::MaterialSource> {
			const auto checkedMaterial = GPUParticlesMesh::Integration::ParseMaterial([&](const char* key) { return ini.GetValue(section, key); },
				[&](const char* key) { warning(section, key, "invalid material input; default retained"); });
			if(!checkedMaterial)return std::unexpected(checkedMaterial.error());
			const auto& m = *checkedMaterial;
			const std::string identity = std::string_view(section).starts_with("MeshMaterial:") ? std::string(section + 13) : std::string{};
			parsed.meshMaterialInputs[identity] = m;
			const char* keys[]{"BaseColor","Opacity","EmissionColor","EmissionStrength","BaseColorTexture","OpacityTexture","EmissionTexture"};
			uint32_t mask = 0; for (uint32_t bit = 0; bit < std::size(keys); ++bit) if (ini.GetValue(section,keys[bit])) mask |= 1u << bit;
			parsed.meshMaterialAuthored[identity] = mask;
			GPUParticlesMesh::Asset::MaterialSource source;
			source.baseColor = {m.baseColor[0], m.baseColor[1], m.baseColor[2], m.opacity};
			for (size_t channel = 0; channel < 3; ++channel)
				source.emission[channel] = (m.textures[3].empty() ? m.emissionColor[channel] : 1.0f) * (m.emissionStrengthSpecified ? m.emissionStrength : 1.0f);
			source.baseColorTexture.path = m.textures[0]; source.opacityTexture.path = m.textures[1]; source.emissionTexture.path = m.textures[3];
			source.metallic = surface.metallic; source.roughness = surface.roughness; source.ambientOcclusion = surface.occlusion; source.explicitMetallicRoughness = true;
			source.normalTexture.path = surface.textures[0]; source.metallicTexture.path = surface.textures[1]; source.roughnessTexture.path = surface.textures[2]; source.ambientOcclusionTexture.path = surface.textures[3];
			return source;
		};
		// A complete explicit fallback also authorizes unsupported native materials; mere PBR knobs do not.
		const auto fallback = readMaterial("MeshMaterial", parsed.mesh.surface);
		if(!fallback){warning("MeshMaterial","texture",fallback.error().message);return false;}
		if (ini.GetValue("MeshMaterial", "BaseColor") || ini.GetValue("MeshMaterial", "BaseColorTexture"))
			parsed.meshFallback = *fallback;
		CSimpleIniA::TNamesDepend sections; ini.GetAllSections(sections);
		for (const auto& section : sections) {
			const std::string name = section.pItem;
			if (!name.starts_with("MeshMaterial:") || name.size() == 13) continue;
			if (parsed.meshSurfaces.size() >= settings.MeshMaterials) { warning(name.c_str(), "section", "material override count exceeds MeshMaterials; emitter rejected"); return false; }
			const auto slot = name.substr(13);
			const auto surface = GPUParticlesMesh::ParseSurface([&](const char* key) { return ini.GetValue(name.c_str(), key); },
				[&](const char* key, const char* message) { warning(name.c_str(), key, message); }, parsed.mesh.surface);
			parsed.meshSurfaces[slot] = surface;
			parsed.meshSurfaceAuthored[slot] = surfaceMask(name.c_str());
			const auto source = readMaterial(name.c_str(), surface);
			if(!source){warning(name.c_str(),"texture",source.error().message);return false;}
			if (ini.GetValue(name.c_str(), "BaseColor") || ini.GetValue(name.c_str(), "BaseColorTexture")) parsed.meshMaterials[slot] = *source;
		}
	}
	if (parsed.renderMode == RenderMode::Ribbon) {
		parsed.ribbon = GPUParticlesRibbon::Parse(
			[&](const char* section, const char* key) { return ini.GetValue(section, key); },
			[&](const char* section, const char* key, const std::string& effective) {
				logger::warn("[GPU Particles] Ribbon '{}': [{}] {}='{}'; {} (this configuration generation)", parsed.fileName, section, key, ini.GetValue(section, key, ""), effective);
			});
	}
	// Keep the existing Volume-only producer predicate unchanged; it is not a three-state dispatcher.
	parsed.volume = parsed.renderMode == RenderMode::Volume;
	// Missing means legacy behaviour, not a change in the global L4 setting.
	parsed.castShadows = parsed.volume;
	if (const char* cast = ini.GetValue("Shadow", "CastShadows")) {
		parsed.castShadows = EqualsIgnoreCase(cast, "On");
		if (!parsed.castShadows && !EqualsIgnoreCase(cast, "Off"))
			logger::warn("[GPU Particles] Emitter '{}': [Shadow] CastShadows='{}' must be On or Off; casting disabled", parsed.fileName, cast);
	}
	if (parsed.renderMode == RenderMode::CrossBillboard) {
		parsed.cross = GPUParticlesCross::Parse(
			[&](const char* section, const char* key) { return ini.GetValue(section, key); },
			[&](const char* section, const char* key, const std::string& effective) {
				logger::warn("[GPU Particles] Emitter '{}': [{}] {}='{}' invalid/range order; effective '{}' (this configuration generation)", parsed.fileName, section, key, ini.GetValue(section, key, ""), effective);
			});
	} else if (parsed.renderMode != RenderMode::Mesh && (ini.GetSectionSize("CrossBillboard") >= 0 || ini.GetSectionSize("Orientation") >= 0 || ini.GetSectionSize("Rotation") >= 0)) {
		logger::warn("[GPU Particles] Emitter '{}': CrossBillboard/Orientation/Rotation sections are not consumed by RenderMode='{}'", parsed.fileName, renderMode);
	}
	if (parsed.volume) {
		// Reference-quality fullscreen integration scans only this emitter's quota.
		// Opting in without an explicit quota must not scan 4096 default slots.
		parsed.maxParticles = 1;
		parsed.volumeAsset = GetIniString(ini, "Volume", "Asset", "");
		const std::string volumeType = GetIniString(ini, "Volume", "Type", "Cloud");
		if (EqualsIgnoreCase(volumeType, "Smoke"))
			parsed.volumeShading.multiScatter = 0.04f;
		else if (EqualsIgnoreCase(volumeType, "Dust"))
			parsed.volumeShading.multiScatter = 0.08f;
		else if (EqualsIgnoreCase(volumeType, "Mist"))
			parsed.volumeShading.multiScatter = 0.15f;
		else {
			if (!EqualsIgnoreCase(volumeType, "Cloud"))
				WarnUnimplementedValue(parsed.name, "Volume", "Type", volumeType, "Cloud");
			parsed.volumeShading.multiScatter = 0.25f;
		}
		if (ini.GetValue("Volume", "MultiScatter", nullptr) != nullptr)
			parsed.volumeShading.multiScatter = std::clamp(GetIniFloat(ini, "Volume", "MultiScatter", parsed.volumeShading.multiScatter), 0.0f, 1.0f);
		parsed.volumeShading.shadowStrength = std::clamp(GetIniFloat(ini, "Volume", "ShadowStrength", parsed.volumeShading.shadowStrength), 0.0f, 4.0f);
		parsed.volumeShading.scatteringG = std::clamp(GetIniFloat(ini, "Volume", "ScatteringG", parsed.volumeShading.scatteringG), -0.85f, 0.85f);
		parsed.volumeShading.ambientOcclusion = std::clamp(GetIniFloat(ini, "Volume", "AmbientOcclusion", parsed.volumeShading.ambientOcclusion), 0.0f, 4.0f);
		parsed.volumeShading.maxSteps = std::clamp(GetIniUInt(ini, "Volume", "MaxSteps", parsed.volumeShading.maxSteps), 8u, 96u);
		try {
			(void)GPUParticlesVolume::Renderer::AssetKey(parsed.volumeAsset);
		} catch (const std::exception& error) {
			logger::warn("[GPU Particles] Emitter '{}': {}; volume emitter disabled", parsed.name, error.what());
			return false;
		}
	} else if (parsed.renderMode == RenderMode::Billboard && !EqualsIgnoreCase(renderMode, "Billboard")) {
		WarnUnimplementedValue(parsed.name, "Emitter", "RenderMode", renderMode, "Billboard");
	}

	// Depth occlusion (docs/particle-emission-pool.md section 16.3). Inherit is what an INI
	// that says nothing gets, and it is deliberately the only value that follows the panel's
	// master toggle: On / Off are per content overrides that win over it, which is what lets a
	// light shaft stay visible through a wall while everything else is occluded. An
	// unrecognised value is reported and read as Inherit, the same rule BlendMode and
	// RenderMode follow, because a typo that silently turns occlusion off is exactly the kind
	// of quiet failure this parser is meant to stop.
	const std::string depthTest = GetIniString(ini, "Emitter", "DepthTest", "Inherit");
	if (EqualsIgnoreCase(depthTest, "Inherit")) {
		parsed.depthTest = DepthTest::Inherit;
	} else if (EqualsIgnoreCase(depthTest, "On")) {
		parsed.depthTest = DepthTest::On;
	} else if (EqualsIgnoreCase(depthTest, "Off")) {
		parsed.depthTest = DepthTest::Off;
	} else {
		logger::warn("[GPU Particles] Emitter '{}': [Emitter] DepthTest = '{}' is not one of Inherit / On / Off; using 'Inherit' (which follows the panel's Depth Occlusion toggle)",
			parsed.name, depthTest);
	}
	// The slot count is only a request here: LoadEmitters() truncates it to whatever
	// the shared pool has left, in load order (docs/particle-emission-pool.md
	// section 10, step 3). The clamp to ParticleCapacity happens there, where every
	// emitter is known, instead of per file.
	parsed.maxParticles = GetIniUInt(ini, "Emitter", "MaxParticles", parsed.maxParticles);
	const auto contact = GPUParticlesContact::Parse(ini.GetValue("Collision", "Mode"),
		ini.GetValue("Collision", "Restitution"), ini.GetValue("Collision", "TangentialDamping"));
	if (!contact) {
		logger::warn("[GPUParticles Contact] '{}' rejected: invalid [Collision] value", parsed.fileName);
		return false;
	}
	parsed.contact = *contact;
	if (parsed.contact.mode != GPUParticlesContact::Mode::Off &&
		(parsed.volume || parsed.renderMode == RenderMode::Ribbon || !GPUParticlesContact::NativeContactSupported())) {
		logger::warn("[GPUParticles Contact] '{}' rejected: unsupported render mode or runtime", parsed.fileName);
		return false;
	}
	parsed.spawnRate = GetIniFloat(ini, "Emission", "SpawnRate", parsed.spawnRate);
	// Distance mode: particles per world unit travelled rather than per second, which
	// holds the density steady for an emitter that rides something fast (a trail, a
	// wheel track, a flight path). It stacks with SpawnRate instead of replacing it,
	// and 0 leaves it off, so an INI written before this existed keeps its behaviour.
	parsed.spawnRateDistance = std::max(GetIniFloat(ini, "Emission", "SpawnRateDistance", parsed.spawnRateDistance), 0.0f);
	parsed.spawnRateArea = std::max(GetIniFloat(ini, "Emission", "SpawnRateArea", parsed.spawnRateArea), 0.0f);
	// Ceiling on the rate modes for a single frame. A stalled frame (a load, a
	// breakpoint) can make the accumulator arbitrarily large, so this is what stops it
	// dumping a whole quota at once; bursts are discrete events and are not subject to
	// it. See docs/particle-emission-pool.md section 5.4.
	parsed.maxSpawnPerFrame = std::max(GetIniUInt(ini, "Emission", "MaxSpawnPerFrame", parsed.maxSpawnPerFrame), 1u);

	parsed.lifeMin = GetIniFloat(ini, "Life", "LifeMin", parsed.lifeMin);
	parsed.lifeMax = GetIniFloat(ini, "Life", "LifeMax", parsed.lifeMax);

	parsed.radius = std::max(GetIniFloat(ini, "Shape", "Radius", parsed.radius), 0.0f);

	// Data driven [Shape] block. The Type name resolves through kShapeKinds and every
	// key below is read the same way regardless of the kind; a shape only contributes a
	// default mode and the validation it needs. That is what keeps a new shape from
	// turning into another branch in this parser.
	const std::string shapeTypeName = GetIniString(ini, "Shape", "Type", "Sphere");
	uint32_t defaultMode = kShapeModeVolume;
	bool implemented = true;
	if (!FindShapeKind(shapeTypeName, parsed.shape.type, defaultMode, implemented)) {
		logger::warn("[GPU Particles] Emitter '{}': [Shape] Type = '{}' is unknown; using 'Sphere'. Known: Sphere, Point, Box, Cone, Cylinder, PointCloud",
			parsed.name, shapeTypeName);
		parsed.shape.type = ShapeType::Sphere;
		defaultMode = kShapeModeVolume;
	} else if (!implemented) {
		logger::warn("[GPU Particles] Emitter '{}': [Shape] Type = '{}' is reserved but not implemented yet; using 'Sphere'",
			parsed.name, shapeTypeName);
		parsed.shape.type = ShapeType::Sphere;
		defaultMode = kShapeModeVolume;
	}

	parsed.shape.mode = defaultMode;
	if (const char* value = ini.GetValue("Shape", "Mode")) {
		uint32_t parsedMode = 0;
		if (ParseShapeMode(value, parsedMode)) {
			parsed.shape.mode = parsedMode;
		} else {
			logger::warn("[GPU Particles] Emitter '{}': [Shape] Mode = '{}' is not a combination of Volume / Surface / Sequential; using '{}'",
				parsed.name, value, (defaultMode & kShapeModeSurface) != 0u ? "Surface" : "Volume");
		}
	}
	parsed.shape.surfaceBias = std::clamp(GetIniFloat(ini, "Shape", "SurfaceBias", parsed.shape.surfaceBias), 0.0f, 1.0f);
	parsed.shape.jitter = std::max(GetIniFloat(ini, "Shape", "Jitter", parsed.shape.jitter), 0.0f);
	parsed.shape.height = std::max(GetIniFloat(ini, "Shape", "Height", parsed.shape.height), 0.0f);
	parsed.shape.angle = std::clamp(GetIniFloat(ini, "Shape", "Angle", parsed.shape.angle), 0.0f, 85.0f);
	if (const char* value = ini.GetValue("Shape", "HalfExtents"))
		ParseFloat3(value, parsed.shape.halfExtents);
	parsed.shape.halfExtents.x = std::max(parsed.shape.halfExtents.x, 0.0f);
	parsed.shape.halfExtents.y = std::max(parsed.shape.halfExtents.y, 0.0f);
	parsed.shape.halfExtents.z = std::max(parsed.shape.halfExtents.z, 0.0f);
	if (const char* value = ini.GetValue("Shape", "Scale"))
		ParseFloat3(value, parsed.shape.scale);
	parsed.shape.cloudPath = GetIniString(ini, "Shape", "Cloud", "");
	if (parsed.shape.cloudPath.empty())
		parsed.shape.cloudPath = GetIniString(ini, "Shape", "File", "");
	const std::string meshSourceName = GetIniString(ini, "Shape", "Source", "File");
	if (EqualsIgnoreCase(meshSourceName, "Scene")) {
		parsed.shape.meshSource = MeshShapeSource::Scene;
	} else {
		if (!EqualsIgnoreCase(meshSourceName, "File"))
			logger::warn("[GPU Particles] Emitter '{}': [Shape] Source = '{}' is unknown; using 'File'", parsed.name, meshSourceName);
		parsed.shape.meshSource = MeshShapeSource::File;
	}
	parsed.shape.meshUseSurfaceNormal = GetIniInt(ini, "Shape", "UseSurfaceNormal", 0) != 0;
	parsed.shape.meshNormalSmooth = std::clamp(GetIniFloat(ini, "Shape", "NormalSmooth", 1.0f), 0.0f, 1.0f);
	parsed.shape.meshNormalSmoothRadius = std::clamp(GetIniFloat(ini, "Shape", "NormalSmoothRadius", 8.0f), 0.5f, 128.0f);
	parsed.shape.meshMaxTriangles = std::clamp(
		static_cast<uint32_t>(std::max(0, GetIniInt(ini, "Shape", "MaxTriangles", static_cast<int>(GPUParticlesMeshEmission::kMaxTriangles)))),
		1u, GPUParticlesMeshEmission::kMaxTriangles);

	// A cone can be authored by base radius or by half angle; the angle form derives the
	// radius here so the GPU block only ever carries one convention.
	if (parsed.shape.type == ShapeType::Cone && parsed.shape.angle > 0.0f && parsed.shape.height > 0.0f)
		parsed.radius = parsed.shape.height * std::tan(parsed.shape.angle * 3.14159265358979323846f / 180.0f);

	// Validate what the selected kind actually needs. A miss falls back to a sphere
	// instead of a silent zero sized emitter, so a typo is visible in the log and in
	// game rather than producing nothing at all.
	switch (parsed.shape.type) {
	case ShapeType::Box:
		if (parsed.shape.halfExtents.x <= 0.0f && parsed.shape.halfExtents.y <= 0.0f && parsed.shape.halfExtents.z <= 0.0f) {
			logger::warn("[GPU Particles] Emitter '{}': [Shape] Type = Box needs HalfExtents = x,y,z; using 'Sphere'", parsed.name);
			parsed.shape.type = ShapeType::Sphere;
		}
		break;
	case ShapeType::Cone:
	case ShapeType::Cylinder:
		if (parsed.shape.height <= 0.0f || parsed.radius <= 0.0f) {
			logger::warn("[GPU Particles] Emitter '{}': [Shape] Type = {} needs Radius and Height; using 'Sphere'",
				parsed.name, parsed.shape.type == ShapeType::Cone ? "Cone" : "Cylinder");
			parsed.shape.type = ShapeType::Sphere;
		}
		break;
	case ShapeType::PointCloud:
		if (parsed.shape.cloudPath.empty()) {
			logger::warn("[GPU Particles] Emitter '{}': [Shape] Type = PointCloud needs Cloud = <path to .csv>; using 'Sphere'", parsed.name);
			parsed.shape.type = ShapeType::Sphere;
			break;
		}
		// A point cloud's volume sample is the point plus a jitter sphere of radius
		// Jitter, so with Jitter = 0 the volume sample IS the surface sample - the two
		// are the same point. SurfaceBias would then have nothing to switch between
		// and the emitter would look the same in Volume, Surface and Both mode, which
		// is the one way this parameter can be genuinely without effect.
		if (parsed.shape.jitter <= 0.0f && (parsed.shape.mode & kShapeModeVolume) != 0u) {
			logger::warn("[GPU Particles] Emitter '{}': [Shape] Type = PointCloud with Jitter = 0 samples the same points in Volume and Surface mode, so SurfaceBias has no effect. Set Jitter to the thickness you want (for example 4.0) to make the volume readable.",
				parsed.name);
		}
		break;
	case ShapeType::Mesh:
		if ((parsed.shape.mode & kShapeModeVolume) != 0u) {
			logger::warn("[GPU Particles] Emitter '{}': [Shape] Type = Mesh only supports Surface sampling (set Jitter > 0 for surface-normal thickness); using 'Surface'",
				parsed.name);
			parsed.shape.mode = (parsed.shape.mode & ~kShapeModeVolume) | kShapeModeSurface;
		}
		if (parsed.shape.meshSource == MeshShapeSource::File &&
			(parsed.shape.cloudPath.empty() || !GPUParticlesMesh::Paths::SafeRelative(parsed.shape.cloudPath) ||
				parsed.shape.cloudPath.size() < 4 ||
				(!EqualsIgnoreCase(parsed.shape.cloudPath.substr(parsed.shape.cloudPath.size() - 4), ".nif") &&
					!EqualsIgnoreCase(parsed.shape.cloudPath.substr(parsed.shape.cloudPath.size() - 4), ".obj")))) {
			logger::warn("[GPU Particles] Emitter '{}': [Shape] Type = Mesh (Source = File) needs File = <safe Data-relative .nif or .obj>; using 'Sphere'",
				parsed.name);
			parsed.shape.type = ShapeType::Sphere;
		}
		break;
	default:
		break;
	}

	parsed.speedMin = GetIniFloat(ini, "Velocity", "SpeedMin", parsed.speedMin);
	parsed.speedMax = GetIniFloat(ini, "Velocity", "SpeedMax", parsed.speedMax);
	parsed.spread = std::clamp(GetIniFloat(ini, "Velocity", "Spread", parsed.spread), 0.0f, 1.0f);

	// Size and colour curves. The two stop keys are read first and expanded into
	// the four curve slots, so an INI that only knows SizeStart / SizeEnd behaves
	// exactly as it did before. Explicit Size0..3 / Color0..3 keys then override
	// whichever slots they name.
	const float sizeStart = GetIniFloat(ini, "Appearance", "SizeStart", parsed.sizeKeys[0]);
	const float sizeEnd = GetIniFloat(ini, "Appearance", "SizeEnd", parsed.sizeKeys[3]);
	parsed.sizeKeys[0] = sizeStart;
	parsed.sizeKeys[1] = sizeStart;
	parsed.sizeKeys[2] = sizeEnd;
	parsed.sizeKeys[3] = sizeEnd;

	for (uint32_t i = 0; i < 4; i++) {
		const std::string key = "Size" + std::to_string(i);
		parsed.sizeKeys[i] = GetIniFloat(ini, "Appearance", key.c_str(), parsed.sizeKeys[i]);
	}
	if (const char* sizeJitterVal = ini.GetValue("Appearance", "SizeJitter")) {
		if (EqualsIgnoreCase(sizeJitterVal, "true") || EqualsIgnoreCase(sizeJitterVal, "on") || EqualsIgnoreCase(sizeJitterVal, "1")) {
			parsed.sizeJitter = true;
		} else if (EqualsIgnoreCase(sizeJitterVal, "false") || EqualsIgnoreCase(sizeJitterVal, "off") || EqualsIgnoreCase(sizeJitterVal, "0")) {
			parsed.sizeJitter = false;
		} else {
			logger::warn("[GPU Particles] Emitter '{}': [Appearance] SizeJitter='{}' must be true/false/on/off/1/0; using true", parsed.fileName, sizeJitterVal);
		}
	}
	parsed.sizeJitterRange = std::clamp(GetIniFloat(ini, "Appearance", "SizeJitterRange", parsed.sizeJitterRange), 0.0f, 0.99f);
	// Soft particles. Both default to 0, which keeps an INI that predates them
	// on the old hard edged look.
	parsed.softness = std::max(GetIniFloat(ini, "Appearance", "Softness", parsed.softness), 0.0f);
	parsed.softenNearFade = std::max(GetIniFloat(ini, "Appearance", "SoftenNearFade", parsed.softenNearFade), 0.0f);
	// How much of the scene's lighting this emitter receives. The default is 0, which
	// leaves the sprite self lit: an emitter that does not ask for the lighting looks
	// exactly as it did before the lighting existed. The value is clamped into 0..1,
	// because it is a blend factor and a value outside that range has no meaning.
	parsed.litAmount = std::clamp(GetIniFloat(ini, "Appearance", "Lit", parsed.litAmount), 0.0f, 1.0f);

	// F3: per-particle clustered scene lighting (opt-in, default off).
	if (const char* emitLightVal = ini.GetValue("Lighting", "EmitLight")) {
		parsed.sceneLight.emitLight = EqualsIgnoreCase(emitLightVal, "true") || EqualsIgnoreCase(emitLightVal, "on") || EqualsIgnoreCase(emitLightVal, "1");
	}
	parsed.sceneLight.radius = GetIniFloat(ini, "Lighting", "LightRadius", parsed.sceneLight.radius);
	parsed.sceneLight.radiusScale = std::max(GetIniFloat(ini, "Lighting", "LightRadiusScale", parsed.sceneLight.radiusScale), 0.01f);
	parsed.sceneLight.intensity = std::max(GetIniFloat(ini, "Lighting", "LightIntensity", parsed.sceneLight.intensity), 0.0f);
	if (const char* tintVal = ini.GetValue("Lighting", "LightColorTint")) {
		float3 tint = parsed.sceneLight.colorTint;
		if (ParseFloat3(tintVal, tint)) {
			parsed.sceneLight.colorTint = float3((std::max)(tint.x, 0.0f), (std::max)(tint.y, 0.0f), (std::max)(tint.z, 0.0f));
		}
	}
	parsed.sceneLight.maxCount = std::clamp(GetIniUInt(ini, "Lighting", "LightMaxCount", parsed.sceneLight.maxCount), 1u, 256u);
	parsed.sceneLight.stride = GetIniUInt(ini, "Lighting", "LightStride", parsed.sceneLight.stride);
	if (const char* attenVal = ini.GetValue("Lighting", "LightAttenuation")) {
		if (EqualsIgnoreCase(attenVal, "InverseSquare")) {
			parsed.sceneLight.useInverseSquare = true;
		} else if (EqualsIgnoreCase(attenVal, "Regular")) {
			parsed.sceneLight.useInverseSquare = false;
		} else {
			logger::warn("[GPU Particles] Emitter '{}': [Lighting] LightAttenuation='{}' must be Regular or InverseSquare; using Regular", parsed.fileName, attenVal);
		}
	}
	if (const char* fadeVal = ini.GetValue("Lighting", "LightFadeInOut")) {
		parsed.sceneLight.fadeInOut = EqualsIgnoreCase(fadeVal, "true") || EqualsIgnoreCase(fadeVal, "on") || EqualsIgnoreCase(fadeVal, "1");
	}
	parsed.sceneLight.maxDistance = std::max(GetIniFloat(ini, "Lighting", "LightMaxDistance", parsed.sceneLight.maxDistance), 0.0f);
	if (const char* colorCurveVal = ini.GetValue("Lighting", "LightUseColorCurve")) {
		parsed.sceneLight.useColorCurve = EqualsIgnoreCase(colorCurveVal, "true") || EqualsIgnoreCase(colorCurveVal, "on") || EqualsIgnoreCase(colorCurveVal, "1");
	}
	parsed.sceneLight.lightSize = std::clamp(GetIniFloat(ini, "Lighting", "LightSize", parsed.sceneLight.lightSize), 0.01f, 50.0f);
	parsed.sceneLight.fadeZoneOverride = std::max(GetIniFloat(ini, "Lighting", "LightFadeZone", parsed.sceneLight.fadeZoneOverride), 0.0f);
	parsed.sceneLight.sizeBiasOverride = std::max(GetIniFloat(ini, "Lighting", "LightSizeBias", parsed.sceneLight.sizeBiasOverride), 0.0f);
	auto stripInlineCommentAndTrim = [](const char* val) -> std::string {
		if (!val) return {};
		std::string s(val);
		if (const size_t commentPos = s.find_first_of(";#"); commentPos != std::string::npos)
			s.erase(commentPos);
		const size_t trimBegin = s.find_first_not_of(" \t\r\n");
		if (trimBegin == std::string::npos) return {};
		const size_t trimEnd = s.find_last_not_of(" \t\r\n");
		return s.substr(trimBegin, trimEnd - trimBegin + 1);
	};
	if (const char* receiveValRaw = ini.GetValue("Lighting", "ReceiveParticleLights")) {
		const std::string receiveVal = stripInlineCommentAndTrim(receiveValRaw);
		if (!receiveVal.empty()) {
			if (EqualsIgnoreCase(receiveVal.c_str(), "OtherEmitters") || EqualsIgnoreCase(receiveVal.c_str(), "Other")) {
				parsed.sceneLight.receiveParticleLights = 0u;
			} else if (EqualsIgnoreCase(receiveVal.c_str(), "All")) {
				parsed.sceneLight.receiveParticleLights = 1u;
			} else if (EqualsIgnoreCase(receiveVal.c_str(), "Off") || EqualsIgnoreCase(receiveVal.c_str(), "None") || EqualsIgnoreCase(receiveVal.c_str(), "false") || EqualsIgnoreCase(receiveVal.c_str(), "0")) {
				parsed.sceneLight.receiveParticleLights = 2u;
			} else {
				logger::warn("[GPU Particles] Emitter '{}': [Lighting] ReceiveParticleLights='{}' must be OtherEmitters, All, or Off; using OtherEmitters", parsed.fileName, receiveValRaw);
				parsed.sceneLight.receiveParticleLights = 0u;
			}
		}
	}
	auto parseMask = [&](const char* val, uint32_t fallback, const char* keyName) -> uint32_t {
		const std::string cleaned = stripInlineCommentAndTrim(val);
		if (cleaned.empty()) return fallback;
		uint32_t mask = 0u;
		size_t pos = 0;
		while (pos < cleaned.size()) {
			size_t sep = cleaned.find_first_of("|,+", pos);
			if (sep == std::string::npos) sep = cleaned.size();
			std::string tok = cleaned.substr(pos, sep - pos);
			const size_t tFirst = tok.find_first_not_of(" \t\r\n");
			if (tFirst != std::string::npos) {
				const size_t tLast = tok.find_last_not_of(" \t\r\n");
				tok = tok.substr(tFirst, tLast - tFirst + 1);
				if (EqualsIgnoreCase(tok.c_str(), "all")) mask |= 0xFFu;
				else if (EqualsIgnoreCase(tok.c_str(), "none") || EqualsIgnoreCase(tok.c_str(), "off")) mask |= 0x00u;
				else if (EqualsIgnoreCase(tok.c_str(), "point") || EqualsIgnoreCase(tok.c_str(), "engine") || EqualsIgnoreCase(tok.c_str(), "scene")) mask |= 0x01u;
				else if (EqualsIgnoreCase(tok.c_str(), "particle") || EqualsIgnoreCase(tok.c_str(), "default")) mask |= 0x02u;
				else if (EqualsIgnoreCase(tok.c_str(), "fire") || EqualsIgnoreCase(tok.c_str(), "custom1") || EqualsIgnoreCase(tok.c_str(), "ch2")) mask |= 0x04u;
				else if (EqualsIgnoreCase(tok.c_str(), "frost") || EqualsIgnoreCase(tok.c_str(), "custom2") || EqualsIgnoreCase(tok.c_str(), "ch3")) mask |= 0x08u;
				else if (EqualsIgnoreCase(tok.c_str(), "magic") || EqualsIgnoreCase(tok.c_str(), "custom3") || EqualsIgnoreCase(tok.c_str(), "ch4")) mask |= 0x10u;
				else if (EqualsIgnoreCase(tok.c_str(), "custom4") || EqualsIgnoreCase(tok.c_str(), "ch5")) mask |= 0x20u;
				else if (EqualsIgnoreCase(tok.c_str(), "custom5") || EqualsIgnoreCase(tok.c_str(), "ch6")) mask |= 0x40u;
				else if (EqualsIgnoreCase(tok.c_str(), "custom6") || EqualsIgnoreCase(tok.c_str(), "ch7")) mask |= 0x80u;
				else {
					char* end = nullptr;
					errno = 0;
					unsigned long parsedNum = std::strtoul(tok.c_str(), &end, 0);
					if (end != tok.c_str() && *end == '\0' && errno != ERANGE && parsedNum <= 0xFFul) {
						mask |= static_cast<uint32_t>(parsedNum);
					} else {
						logger::warn("[GPU Particles] Emitter '{}': [Lighting] {} token '{}' invalid (expected channel name, 0..255, or 0x00..0xFF); using 0x{:02X}", parsed.fileName, keyName, tok, fallback);
						return fallback;
					}
				}
			}
			pos = sep + 1;
		}
		return mask & 0xFFu;
	};
	parsed.sceneLight.emitLightChannel = parseMask(ini.GetValue("Lighting", "EmitLightChannel"), parsed.sceneLight.emitLightChannel, "EmitLightChannel");
	parsed.sceneLight.receiveLightMask = parseMask(ini.GetValue("Lighting", "ReceiveLightMask"), parsed.sceneLight.receiveLightMask, "ReceiveLightMask");
	if (const char* cacheValRaw = ini.GetValue("Lighting", "LightCacheMode")) {
		const std::string cacheVal = stripInlineCommentAndTrim(cacheValRaw);
		if (!cacheVal.empty()) {
			if (EqualsIgnoreCase(cacheVal.c_str(), "Auto")) {
				parsed.sceneLight.lightCacheMode = 0u;
			} else if (EqualsIgnoreCase(cacheVal.c_str(), "FrustumProxy") || EqualsIgnoreCase(cacheVal.c_str(), "Proxy")) {
				parsed.sceneLight.lightCacheMode = 1u;
			} else if (EqualsIgnoreCase(cacheVal.c_str(), "VertexDirect") || EqualsIgnoreCase(cacheVal.c_str(), "Vertex")) {
				parsed.sceneLight.lightCacheMode = 2u;
			} else if (EqualsIgnoreCase(cacheVal.c_str(), "LocalAtlas") || EqualsIgnoreCase(cacheVal.c_str(), "Atlas")) {
				parsed.sceneLight.lightCacheMode = 3u;
			} else {
				logger::warn("[GPU Particles] Emitter '{}': [Lighting] LightCacheMode='{}' invalid; using Auto", parsed.fileName, cacheValRaw);
				parsed.sceneLight.lightCacheMode = 0u;
			}
		}
	}
	if (const char* wrapVal = ini.GetValue("Lighting", "DirWrap")) {
		parsed.sceneLight.dirWrap = std::clamp(GetIniFloat(ini, "Lighting", "DirWrap", parsed.sceneLight.dirWrap), 0.0f, 1.0f);
	} else if (const char* normalWrapVal = ini.GetValue("Lighting", "PointNormalWrap")) {
		(void)normalWrapVal;
		parsed.sceneLight.dirWrap = std::clamp(GetIniFloat(ini, "Lighting", "PointNormalWrap", parsed.sceneLight.dirWrap), 0.0f, 1.0f);
	}

	if (const char* value = ini.GetValue("Shape", "Position"))
		ParseFloat3(value, parsed.position);
	if (const char* value = ini.GetValue("Velocity", "Direction"))
		ParseFloat3(value, parsed.direction);
	if (const char* value = ini.GetValue("Forces", "Gravity"))
		ParseFloat3(value, parsed.gravity);
	GPUParticlesMaterial::ColorCurve colorCurve{};
	for (size_t index = 0; index < colorCurve.size(); ++index) {
		const auto& color = parsed.colorKeys[index];
		colorCurve[index] = { color.x, color.y, color.z, color.w };
	}
	GPUParticlesMaterial::LoadColorCurve(
		[&](const char* key) { return ini.GetValue("Appearance", key); }, colorCurve,
		[&](const char* key) { logger::warn("[GPU Particles] Emitter '{}' invalid [Appearance] {}; preserving this color key's fallback", parsed.fileName, key); });
	for (size_t index = 0; index < colorCurve.size(); ++index) {
		const auto& color = colorCurve[index];
		parsed.colorKeys[index] = float4(color[0], color[1], color[2], color[3]);
	}

	// An inverted range would otherwise turn into a negative lifetime, which the
	// simulation reads as "already dead" and respawns every frame.
	if (parsed.lifeMax < parsed.lifeMin)
		std::swap(parsed.lifeMax, parsed.lifeMin);
	if (parsed.speedMax < parsed.speedMin)
		std::swap(parsed.speedMax, parsed.speedMin);

	// A degenerate direction would collapse the whole emitter onto one point.
	if (parsed.direction.LengthSquared() < 1e-6f)
		parsed.direction = float3(0.0f, 0.0f, 1.0f);

	// Burst mode (docs/particle-emission-pool.md section 7.1). Count 0 keeps it off, and
	// Cycles -1 fires forever. burstTimer and burstsFired are runtime state, still at
	// their defaults here, which is deliberate: a freshly loaded or reloaded emitter
	// then bursts on the first frame it is simulated instead of after one silent
	// interval, which is what a muzzle flash or an eruption wants.
	parsed.burstCount = GetIniUInt(ini, "Burst", "Count", parsed.burstCount);
	parsed.burstInterval = std::max(GetIniFloat(ini, "Burst", "Interval", parsed.burstInterval), 0.01f);
	parsed.burstCycles = GetIniInt(ini, "Burst", "Cycles", parsed.burstCycles);
	if (const auto trigger = GPUParticlesNativeInputs::ParseTriggerEvent(ini.GetValue("Burst", "TriggerEvent")))
		parsed.triggerEvent = *trigger;
	else
		logger::warn("[GPU Particles] Emitter '{}': invalid [Burst] TriggerEvent, using None", parsed.name);
	if (const auto* value = ini.GetValue("Velocity", "SourceVelocityScale")) {
		double scale = 0.0;
		if (GPUParticlesCross::Number(value, scale) && scale >= 0.0 && scale <= 4.0)
			parsed.sourceVelocityScale = static_cast<float>(scale);
		else
			logger::warn("[GPU Particles] Emitter '{}': [Velocity] SourceVelocityScale must be in [0, 4]; using 0", parsed.name);
	}

	logger::info("[GPU Particles] Emitter '{}' ({} particles) loaded from '{}'", parsed.name, parsed.maxParticles, a_path.filename().string());

	a_definition = std::move(parsed);
	return true;
}

const char* GPUParticles::NodeSourceName(int a_source)
{
	switch (static_cast<NodeSource>(a_source)) {
	case NodeSource::Player:
		return "player";
	case NodeSource::CrosshairTarget:
		return "crosshair";
	case NodeSource::ConsoleSelected:
		return "console";
	case NodeSource::Camera:
		return "camera";
	default:
		return "none";
	}
}

bool GPUParticles::GetSourceRefPosition(int a_source, float3& a_out)
{
	switch (static_cast<NodeSource>(a_source)) {
	case NodeSource::Player:
		if (auto* player = RE::PlayerCharacter::GetSingleton()) {
			const auto position = player->GetPosition();
			a_out = float3(position.x, position.y, position.z);
			return true;
		}
		return false;
	case NodeSource::CrosshairTarget:
		if (auto* pick = RE::CrosshairPickData::GetSingleton()) {
			if (auto target = pick->GetActiveTarget().get()) {
				const auto position = target->GetPosition();
				a_out = float3(position.x, position.y, position.z);
				return true;
			}
		}
		return false;
	case NodeSource::ConsoleSelected:
		if (auto selected = RE::Console::GetSelectedRef()) {
			const auto position = selected->GetPosition();
			a_out = float3(position.x, position.y, position.z);
			return true;
		}
		return false;
	case NodeSource::Camera:
		if (auto* camera = RE::Main::WorldRootCamera()) {
			a_out = float3(camera->world.translate.x, camera->world.translate.y, camera->world.translate.z);
			return true;
		}
		return false;
	default:
		return false;
	}
}

RE::NiAVObject* GPUParticles::GetSourceRoot(int a_source, RE::ObjectRefHandle* a_owner)
{
	if (a_owner) *a_owner = {};
	const auto getRoot = [a_owner](RE::TESObjectREFR* ref) -> RE::NiAVObject* {
		auto* root = ref ? ref->Get3D() : nullptr;
		if (root && a_owner && ref->IsHandleValid()) *a_owner = ref->GetHandle();
		return root;
	};
	switch (static_cast<NodeSource>(a_source)) {
	case NodeSource::Player:
		return getRoot(RE::PlayerCharacter::GetSingleton());
	case NodeSource::CrosshairTarget:
		if (auto* pick = RE::CrosshairPickData::GetSingleton()) {
			auto target = pick->GetActiveTarget().get();
			return getRoot(target.get());
		}
		return nullptr;
	case NodeSource::ConsoleSelected: {
		auto selected = RE::Console::GetSelectedRef();
		return getRoot(selected.get());
	}
	case NodeSource::Camera:
		return RE::Main::WorldRootCamera();
	default:
		return nullptr;
	}
}

RE::NiAVObject* GPUParticles::FollowNodePath(RE::NiAVObject* a_root, const std::vector<uint32_t>& a_path)
{
	RE::NiAVObject* current = a_root;
	for (const uint32_t index : a_path) {
		auto* node = netimmerse_cast<RE::NiNode*>(current);
		if (!node) {
			return nullptr;
		}
		auto& children = node->GetChildren();
		// NiTArray sizes are 16 bit, so the index is narrowed to its size_type rather than the
		// other way round: a child count that large cannot exist, and the cast keeps the warning
		// level honest (C4244 is an error in this project).
		using ChildIndex = decltype(children.size());
		if (static_cast<ChildIndex>(index) >= children.size()) {
			return nullptr;
		}
		current = children[static_cast<ChildIndex>(index)].get();
		if (!current) {
			return nullptr;
		}
	}
	return current;
}

void GPUParticles::ApplyAttachments()
{
	GPUParticlesNativeInputs::Inputs::Get().Invalidate();
	// Every emitter is cleared first, so an emitter can never keep a node it was attached
	// to in an earlier frame - the only way an emitter that was not selected could follow
	// a node is a leftover from a previous attachment.
	for (auto& definition : emitters) {
		definition.attachNode.reset();
		definition.attachOwner = {};
		definition.attachRootIdentity = nullptr;
		definition.attachLabel.clear();
		definition.attachRotateDirection = false;
		definition.attachSource = static_cast<int>(NodeSource::ConsoleSelected);
		definition.attachAnchor = static_cast<int>(AttachAnchor::NodeOrigin);
	}

	// One spec per emitter, matched by the emitter's file name. The lookup is a map so
	// that a spec which matches more than one emitter is impossible rather than merely
	// unlikely: the ids are made unique when the emitters are loaded, and a duplicate
	// that slipped through anyway is reported instead of quietly attaching both.
	std::unordered_map<std::string, size_t> emitterById;
	for (size_t index = 0; index < emitters.size(); index++) {
		const auto [position, inserted] = emitterById.emplace(emitters[index].fileName, index);
		if (!inserted) {
			logger::warn("[GPU Particles] Two emitters share the file name '{}'; the attachment table cannot tell them apart",
				emitters[index].fileName);
		}
	}

	for (const auto& spec : settings.Attachments) {
		const auto found = emitterById.find(spec.emitterFile);
		if (found == emitterById.end()) {
			// A spec for an emitter that is not loaded: the file was renamed or removed.
			// It stays in the table so the attachment survives a rename back, but it does
			// not attach anything.
			logger::warn("[GPU Particles] Attachment for '{}' has no matching emitter (the file was renamed or removed); it is kept for later",
				spec.emitterFile);
			continue;
		}

		auto& definition = emitters[found->second];

		// Remember the source even when the node cannot be found, so the panel can say which
		// attachment is dangling instead of showing nothing at all.
		definition.attachSource = spec.source;

		RE::ObjectRefHandle owner;
		auto* root = GetSourceRoot(spec.source, &owner);
		auto* node = root ? FollowNodePath(root, spec.path) : nullptr;
		if (!node) {
			// Keep the label: it is the only place the failed target is still named.
			definition.attachLabel = spec.label + "  [unresolved: source has no 3D, or the path is gone]";
			logger::warn("[GPU Particles] Attachment for '{}' did not resolve ({} / {} child step(s)); keeping the emitter on the INI/player source",
				definition.fileName, NodeSourceName(spec.source), spec.path.size());
			continue;
		}

		definition.attachNode.reset(node);
		definition.attachOwner = owner;
		definition.attachRootIdentity = owner ? root : nullptr;
		definition.attachLabel = spec.label;
		definition.attachRotateDirection = spec.rotateDirection;
		definition.attachAnchor = spec.anchor;

		// Name and world coordinates go to the log as well as the panel: the attachment test is
		// read from the log after the fact, and "which node, exactly where" has to survive a
		// restart without asking the panel to render. Three positions are printed together
		// because they answer three different questions and only their difference is meaningful:
		//   pivot  node->world.translate   - what an engine child node would inherit
		//   bound  node->worldBound.center - the visual middle of this node's geometry
		//   ref    TESObjectREFR::data.location - the engine's own placement of the object,
		//          independent of the node transform, which breaks the "our own upload is the
		//          only reference" circularity.
		const RE::NiPoint3 nodeWorld = node->world.translate;
		const RE::NiPoint3 nodeBound = node->worldBound.center;
		float3 refPosition{};
		const bool haveRef = GetSourceRefPosition(spec.source, refPosition);
		const auto* nodeRtti = node->GetRTTI();
		logger::info("[GPU Particles] Attachment resolved: emitter='{}' source={} node='{}' <{}> pivot=({:.3f}, {:.3f}, {:.3f}) bound=({:.3f}, {:.3f}, {:.3f}) boundRadius={:.2f} ref=({:.3f}, {:.3f}, {:.3f}) haveRef={} anchor={} path={} rotate={}",
			definition.fileName, NodeSourceName(spec.source), node->name.c_str(),
			(nodeRtti && nodeRtti->GetName()) ? nodeRtti->GetName() : "NiAVObject",
			nodeWorld.x, nodeWorld.y, nodeWorld.z,
			nodeBound.x, nodeBound.y, nodeBound.z, node->worldBound.radius,
			refPosition.x, refPosition.y, refPosition.z, haveRef,
			spec.anchor == static_cast<int>(AttachAnchor::BoundsCentre) ? "bounds" : "pivot",
			spec.path.size(), spec.rotateDirection);
	}

	LogAttachmentTable("apply");
}

void GPUParticles::LogAttachmentTable(const char* a_reason)
{
	// The whole table, every time it changes. This is the line that answers "did the
	// press really attach only the emitter I picked": it prints what the table holds and
	// what each loaded emitter ended up with, side by side, so a stray entry and an
	// emitter that follows a node it was not attached to are both visible in the log
	// instead of having to be reproduced in game.
	logger::info("[GPU Particles] Attachment table ({}): {} spec(s), {} emitter(s)",
		a_reason ? a_reason : "update", settings.Attachments.size(), emitters.size());

	for (size_t index = 0; index < settings.Attachments.size(); index++) {
		const auto& spec = settings.Attachments[index];
		logger::info("[GPU Particles]   spec[{}] emitter='{}' source={} path={} label='{}'",
			index, spec.emitterFile, NodeSourceName(spec.source), spec.path.size(), spec.label);
	}

	for (size_t index = 0; index < emitters.size(); index++) {
		const auto& definition = emitters[index];
		logger::info("[GPU Particles]   emitter[{}] file='{}' name='{}' attached={} label='{}'",
			index, definition.fileName, definition.name, definition.attachNode ? "yes" : "no", definition.attachLabel);
	}
}

void GPUParticles::WalkScannedNodes(RE::NiAVObject* a_object, std::vector<uint32_t>& a_path, int a_depth)
{
	if (!a_object || scannedNodes.size() >= kMaxScannedNodes) {
		return;
	}

	ScannedNode entry;
	entry.path = a_path;
	entry.depth = a_depth;
	const char* rawName = a_object->name.c_str();
	entry.name = (rawName && *rawName) ? rawName : std::string();
	const auto* rtti = a_object->GetRTTI();
	entry.type = (rtti && rtti->GetName()) ? rtti->GetName() : "NiAVObject";
	entry.worldPosition = float3(a_object->world.translate.x, a_object->world.translate.y, a_object->world.translate.z);

	// Formatted once at scan time: the picker redraws continuously and can hold hundreds of
	// rows, so building these strings per frame would be wasteful for no gain.
	const std::string displayName = entry.name.empty() ? std::string("<unnamed>") : entry.name;
	char buffer[320];
	std::snprintf(buffer, sizeof(buffer), "%*s[%u] %s  <%s>  (%.1f, %.1f, %.1f)",
		a_depth * 2, "",
		a_path.empty() ? 0u : a_path.back(),
		displayName.c_str(), entry.type.c_str(),
		entry.worldPosition.x, entry.worldPosition.y, entry.worldPosition.z);
	entry.label = buffer;
	scannedNodes.push_back(std::move(entry));

	if (a_depth >= kMaxScanDepth) {
		return;
	}

	auto* node = netimmerse_cast<RE::NiNode*>(a_object);
	if (!node) {
		return;
	}
	auto& children = node->GetChildren();
	for (decltype(children.size()) i = 0; i < children.size(); i++) {
		if (scannedNodes.size() >= kMaxScannedNodes) {
			return;
		}
		a_path.push_back(static_cast<uint32_t>(i));
		WalkScannedNodes(children[i].get(), a_path, a_depth + 1);
		a_path.pop_back();
	}
}

void GPUParticles::ScanNodesForGui(int a_source)
{
	scannedNodes.clear();
	scanSelection = -1;
	scannedRoot.reset();
	scanSource = std::clamp(a_source, 0, static_cast<int>(NodeSource::Count) - 1);

	auto* root = GetSourceRoot(scanSource);
	if (!root) {
		char buffer[256];
		std::snprintf(buffer, sizeof(buffer), "%s: no 3D available (source not loaded, or nothing selected)",
			NodeSourceName(scanSource));
		scanStatus = buffer;
		return;
	}

	// Holding the root keeps the whole subtree alive while the picker is shown, because the
	// rows store index paths rather than pointers.
	scannedRoot.reset(root);
	std::vector<uint32_t> path;
	WalkScannedNodes(root, path, 0);

	char buffer[256];
	std::snprintf(buffer, sizeof(buffer), "%zu node(s) from %s%s", scannedNodes.size(), NodeSourceName(scanSource),
		scannedNodes.size() >= kMaxScannedNodes ? " (list capped)" : "");
	scanStatus = buffer;
}

void GPUParticles::AttachSelectedEmitter()
{
	if (emitters.empty() || scanSelection < 0 || scanSelection >= static_cast<int>(scannedNodes.size())) {
		return;
	}

	attachTargetEmitter = std::clamp(attachTargetEmitter, 0, static_cast<int>(emitters.size()) - 1);
	auto& definition = emitters[attachTargetEmitter];
	const auto& node = scannedNodes[scanSelection];

	NodeAttachmentSpec spec;
	spec.emitterFile = definition.fileName;
	spec.source = scanSource;
	spec.path = node.path;
	spec.rotateDirection = attachRotateDirection;
	spec.anchor = attachAnchor;
	const std::string displayName = node.name.empty() ? std::string("<unnamed>") : node.name;
	spec.label = std::string(NodeSourceName(scanSource)) + ": " + displayName + " <" + node.type + ">";

	// One attachment per emitter: replacing is what makes the picker a "move it here" tool
	// rather than a pile of stale specs. The key is the emitter's file name, so this
	// touches this emitter's entry and nothing else - an emitter that is not the target
	// keeps its own spec, or keeps having none.
	std::erase_if(settings.Attachments, [&](const NodeAttachmentSpec& a_spec) {
		return a_spec.emitterFile == spec.emitterFile;
	});
	settings.Attachments.push_back(std::move(spec));
	ApplyAttachments();

	// Log the click itself, with the coordinates the list showed and whether the resolve that
	// followed actually found the node. The resolved world position is logged again by
	// ApplyAttachments(), so a moving target shows both the scanned and the live value.
	const RE::NiPoint3 clickedWorld = definition.attachNode ? definition.attachNode->world.translate :
	                                                          RE::NiPoint3(node.worldPosition.x, node.worldPosition.y, node.worldPosition.z);
	logger::info("[GPU Particles] Attach: emitter[{}]='{}' name='{}' source={} node='{}' <{}> world=({:.2f}, {:.2f}, {:.2f}) path={} rotate={} resolved={}",
		attachTargetEmitter, definition.fileName, definition.name, NodeSourceName(scanSource), node.name.c_str(), node.type.c_str(),
		clickedWorld.x, clickedWorld.y, clickedWorld.z, node.path.size(), attachRotateDirection,
		definition.attachNode ? "yes" : "no");
}

void GPUParticles::DetachSelectedEmitter()
{
	if (emitters.empty()) {
		return;
	}

	attachTargetEmitter = std::clamp(attachTargetEmitter, 0, static_cast<int>(emitters.size()) - 1);
	const auto& definition = emitters[attachTargetEmitter];
	const auto removed = std::erase_if(settings.Attachments, [&](const NodeAttachmentSpec& a_spec) {
		return a_spec.emitterFile == definition.fileName;
	});
	if (removed > 0) {
		// Log the label before ApplyAttachments() clears it, so the log shows which node the
		// emitter was actually on, not just that the spec disappeared.
		logger::info("[GPU Particles] Detach: emitter[{}]='{}' previous node='{}' ({} spec(s) removed)",
			attachTargetEmitter, definition.fileName, definition.attachLabel, removed);
		ApplyAttachments();
	}
}

/**
 * @brief Resolves the emitter's emission origin in absolute world space.
 * @details The INI Shape/Position, or the player's reference position while FollowPlayer
 * is on, plus the Follow offset in either case - unless the panel's source override is on,
 * which short circuits all three and returns the probe triplet as is (section 17.9).
 * World space is where the origin has to
 * live: both the sub frame interpolation and the distance mode compare two frames of it,
 * and the camera relative space the renderer consumes moves every frame the camera does
 * (docs/particle-emission-pool.md section 4.2). The offset is applied in both branches on
 * purpose, so toggling FollowPlayer off does not silently drop it back to the bare INI
 * position.
 *
 * @note FollowPlayer uses TESObjectREFR::data.location (player->GetPosition()), the
 * reference's own absolute world position, exactly like the INI Shape/Position it
 * replaces. Get3D()->world.translate is deliberately NOT used: in first person Get3D()
 * returns the first person camera rig, so the origin would collapse onto the eye
 * (invisible), while in third person it sits on the body node only a metre from the
 * camera and reads as camera bound.
 *
 * The one deliberate exception to that note is EmitterDefinition::attachNode: attaching to a
 * node is an explicit request for that node's world transform, so the node branch returns
 * `world.translate` (not the reference location) and takes precedence over the override and
 * over FollowPlayer. The panel's Node Attachment section is the only thing that sets it.
 */
float3 GPUParticles::ResolveWorldOrigin(const EmitterDefinition& a_definition) const
{
	// An attached engine node wins over everything below. This is the "B class" relationship:
	// an engine particle system hangs under a node and inherits that node's world transform, so
	// its emitter sits wherever the object is. Reproducing it here is also the test: a cloud
	// that stays glued to a world object while only the camera rotates clears the emission side,
	// and a cloud that still slides then convicts the projection instead. The node's
	// world.translate is read every frame, so animation and parent transforms are picked up
	// without any extra bookkeeping on our side.
	if (a_definition.attachNode) {
		// Two anchors, because a node's pivot is not necessarily the visible object: a furniture
		// root sits at its use point on the floor while its mesh reaches up to the tabletop. The
		// panel picks which one, and both are logged, so the difference is a number rather than
		// an argument.
		RE::NiPoint3 position = a_definition.attachNode->world.translate;
		if (a_definition.attachAnchor == static_cast<int>(AttachAnchor::BoundsCentre)) {
			position = a_definition.attachNode->worldBound.center;
		}
		return float3(position.x, position.y, position.z);
	}

	// The panel's source override wins over everything below, and it is the only branch that
	// does not look at a_definition at all. It exists because the three preset buttons used
	// to write Settings::InjectX/Y/Z and nothing else, and that triplet's only consumer was
	// PerFrameData::debugParticlePos - read by RenderVS.hlsl alone. So the press moved the
	// projection probe's input while the emission source stayed exactly where the INI or the
	// player put it, which is why the panel's own "World source" line did not budge
	// (docs/particle-emission-pool.md section 17.9). Routing the override through here makes
	// the buttons move the thing the readout names, and makes it the sim's real spawn point:
	// EmitCS.hlsl spawns at EmitterData::position and SimulateCS.hlsl interpolates from
	// prevPosition towards it, both of which are built from this function's return value.
	//
	// The Follow offset is deliberately skipped rather than added: an absolute point that a
	// slider can silently shift would put back exactly the ambiguity this override is here to
	// remove ("did the press do nothing, or did the offset eat it?"). Every emitter resolves
	// to the same point while it is on, which is the point.
	if (sourceOverride)
		return float3(settings.InjectX, settings.InjectY, settings.InjectZ);

	// The offset is resolved once and added to both branches: with FollowPlayer on it
	// nudges the emitter off the player's reference position, with it off it nudges it
	// off the INI Shape/Position. Keeping it here (rather than inside the FollowPlayer
	// branch) is what stops the offset from collapsing to zero on the toggle.
	const float3 offset(settings.FollowOffsetX, settings.FollowOffsetY, settings.FollowOffsetZ);

	float3 worldOrigin = a_definition.position + offset;
	if (settings.FollowPlayer) {
		if (auto* player = RE::PlayerCharacter::GetSingleton()) {
			const auto playerPosition = player->GetPosition();
			worldOrigin = float3(playerPosition.x, playerPosition.y, playerPosition.z) + offset;
		}
	}

	return worldOrigin;
}

/**
 * @brief Particles the rate modes (rate over time, rate over distance) owe this frame.
 * @details Step 2 of docs/particle-emission-pool.md section 10, i.e. the accumulator of
 * section 5.1. Both rates add into one persistent remainder carried on the definition,
 * the integer part is what gets emitted and the fraction stays behind for the next
 * frame - which is what lets a rate below one particle per frame (0.5/s) still emit
 * instead of flooring to nothing on every single frame.
 *
 * The distance term measures the origin's own movement, so an emitter riding something
 * fast lays down a constant number of particles per world unit rather than per second.
 * Both terms are world space quantities, which is why the travel distance is handed in
 * rather than measured here.
 *
 * The per frame cap clips the integer part only (section 5.4): a stalled frame that has
 * built a backlog has that backlog dropped rather than queued, while the fraction
 * belonging to the current schedule survives.
 */
GPUParticles::EmissionScheduleResult GPUParticles::AdvanceEmissionSchedule(
	const EmitterDefinition& a_definition,
	GPUParticlesKernel::EmissionClockState& a_clock,
	float a_deltaTime,
	float a_travelDistance,
	float a_surfaceArea,
	float a_rateScale,
	uint32_t a_logicalQuota,
	uint64_t a_manualBurstParticles) noexcept
{
	EmissionScheduleResult result{};
	if (a_logicalQuota == 0)
		return result;

	const float rateScale = std::max(a_rateScale, 0.0f);
	if (a_deltaTime > 0.0f)
		a_clock.accumulator += std::max(a_definition.spawnRate, 0.0f) * rateScale * a_deltaTime;
	if (a_deltaTime > 0.0f && a_surfaceArea > 0.0f && a_definition.spawnRateArea > 0.0f)
		a_clock.accumulator += a_definition.spawnRateArea * a_surfaceArea * rateScale * a_deltaTime;
	if (a_travelDistance > 0.0f)
		a_clock.accumulator += std::max(a_definition.spawnRateDistance, 0.0f) * rateScale * a_travelDistance;

	const float whole = std::floor(a_clock.accumulator);
	a_clock.accumulator -= whole;
	const uint32_t capped = static_cast<uint32_t>(std::min(whole, static_cast<float>(a_definition.maxSpawnPerFrame)));
	result.rateCount = std::min(capped, a_logicalQuota);

	if (a_definition.burstCount > 0 && a_deltaTime > 0.0f &&
		(a_definition.burstCycles < 0 || a_clock.burstsFired < a_definition.burstCycles)) {
		a_clock.burstTimer -= a_deltaTime;
		if (a_clock.burstTimer <= 0.0f) {
			a_clock.burstTimer += a_definition.burstInterval;
			if (a_clock.burstTimer <= 0.0f)
				a_clock.burstTimer = a_definition.burstInterval;
			a_clock.burstsFired++;
			result.autoBurst = a_definition.burstCount;
		}
	}

	result.manualBurst = a_manualBurstParticles;
	const uint64_t requested = static_cast<uint64_t>(result.rateCount) + static_cast<uint64_t>(result.autoBurst) + result.manualBurst;
	result.totalSpawnCount = static_cast<uint32_t>(std::min<uint64_t>(requested, a_logicalQuota));
	return result;
}

uint32_t GPUParticles::ComputeSpawnCount(EmitterDefinition& a_definition, float a_deltaTime, float a_travelDistance, uint32_t a_totalSlots, float a_surfaceArea) const
{
	if (a_totalSlots == 0)
		return 0;

	float& accumulator = a_definition.emissionAccumulator;

	// A zero or negative delta time (a paused menu, the first frame) must not drain the
	// accumulator, so each term is skipped rather than evaluated to zero.
	if (a_deltaTime > 0.0f)
		accumulator += std::max(a_definition.spawnRate, 0.0f) * a_deltaTime;
	if (a_deltaTime > 0.0f && a_surfaceArea > 0.0f && a_definition.spawnRateArea > 0.0f)
		accumulator += a_definition.spawnRateArea * a_surfaceArea * a_deltaTime;
	if (a_travelDistance > 0.0f)
		accumulator += std::max(a_definition.spawnRateDistance, 0.0f) * a_travelDistance;

	// Split the whole particles from the fraction *before* the cap, so the cap can only
	// ever drop a backlog and never the remainder that is still being earned.
	const float whole = std::floor(accumulator);
	accumulator -= whole;

	const uint32_t capped = static_cast<uint32_t>(std::min(whole, static_cast<float>(a_definition.maxSpawnPerFrame)));
	// The quota is the hard ceiling: more than the emitter owns cannot be spawned.
	return std::min(capped, a_totalSlots);
}

float GPUParticles::ResolveEmissionSurfaceArea(const EmitterDefinition& a_definition, size_t a_emitterIndex) const
{
	constexpr float kPi = 3.14159265358979323846f;
	switch (a_definition.shape.type) {
	case ShapeType::Mesh:
		if (a_definition.shape.meshSource == MeshShapeSource::Scene) {
			std::shared_ptr<GPUParticlesMeshEmission::Surface> sceneSurface;
			DirectX::XMFLOAT4X4 sceneTransform{};
			bool sceneApplyTransform = false;
			if (meshSceneCapture.ResolveForEmit(static_cast<uint32_t>(a_emitterIndex), sceneSurface, sceneTransform, sceneApplyTransform) &&
				sceneSurface && sceneSurface->hasCachedArea) {
				return sceneSurface->cachedTotalArea;
			}
			return 0.0f;
		}
		if (a_emitterIndex < meshEmissionSurfaces.size()) {
			const auto& surf = meshEmissionSurfaces[a_emitterIndex];
			if (surf && surf->hasCachedArea) {
				const float sx = std::abs(a_definition.shape.scale.x);
				const float sy = std::abs(a_definition.shape.scale.y);
				const float sz = std::abs(a_definition.shape.scale.z);
				const float areaScale = std::sqrt((sx * sy) * (sx * sy) + (sy * sz) * (sy * sz) + (sz * sx) * (sz * sx)) / 1.7320508f;
				return surf->cachedTotalArea * areaScale;
			}
		}
		return 0.0f;
	case ShapeType::Sphere:
		return 4.0f * kPi * a_definition.radius * a_definition.radius;
	case ShapeType::Box:
		return 8.0f * (a_definition.shape.halfExtents.x * a_definition.shape.halfExtents.y +
			a_definition.shape.halfExtents.y * a_definition.shape.halfExtents.z +
			a_definition.shape.halfExtents.z * a_definition.shape.halfExtents.x);
	case ShapeType::Cylinder:
		return 2.0f * kPi * a_definition.radius * (a_definition.shape.height + a_definition.radius);
	case ShapeType::Cone:
		return kPi * a_definition.radius * (a_definition.radius + std::sqrt(a_definition.radius * a_definition.radius + a_definition.shape.height * a_definition.shape.height));
	default:
		return 0.0f;
	}
}

/**
 * @brief Particles a burst owes this frame, 0 when no burst is due.
 * @details Step 2 of docs/particle-emission-pool.md section 10, burst mode (section
 * 7.2). A burst is a discrete event - a muzzle flash, an eruption, a footfall - which is
 * why its count is deliberately NOT subject to maxSpawnPerFrame: that cap exists to tame
 * the continuous rates, and applying it here would silently cut an eruption short. The
 * caller clamps the frame's total to the emitter's quota, which is the real ceiling.
 *
 * burstTimer starts at 0 (runtime state, never INI content), so a freshly loaded or
 * reloaded emitter fires its first burst on the first frame it is simulated rather than
 * after one silent interval. That is the game intuitive reading for a burst source: the
 * muzzle flash happens when the emitter appears, not a second later.
 */
uint32_t GPUParticles::UpdateBurst(EmitterDefinition& a_definition, float a_deltaTime) const
{
	if (a_definition.burstCount == 0 || a_deltaTime <= 0.0f)
		return 0;

	// Cycles < 0 fires forever; anything else stops once that many bursts have gone out.
	if (a_definition.burstCycles >= 0 && a_definition.burstsFired >= a_definition.burstCycles)
		return 0;

	a_definition.burstTimer -= a_deltaTime;
	if (a_definition.burstTimer > 0.0f)
		return 0;

	// Fired. Adding the interval instead of assigning it keeps the long run cadence on
	// the interval even though frames land off it. A single frame longer than a whole
	// interval would leave the timer negative and fire again next frame, so it is
	// snapped back to the interval: one stalled frame (a load, a breakpoint) owes one
	// burst, not a run of them that the quota could not absorb anyway.
	a_definition.burstTimer += a_definition.burstInterval;
	if (a_definition.burstTimer <= 0.0f)
		a_definition.burstTimer = a_definition.burstInterval;

	a_definition.burstsFired++;
	return a_definition.burstCount;
}

/**
 * @brief Slot count of the pool the loaded emitters occupy.
 * @details Size only the admitted partitions. A request rejected by the shared pool
 * or Mesh resource budget owns no range. quotaCapacity separately detects a new setting.
 */
uint32_t GPUParticles::ComputeTotalSlots() const
{
	const uint32_t staticSlots = ComputeStaticTotalSlots();
	return staticSlots + ComputeDynamicSuperblocks(staticSlots) * GPUParticlesKernel::TwoLevelSlabAllocator::kSuperblockSlots;
}


GPUParticles::EmitterData GPUParticles::BuildEmitterData(const EmitterDefinition& a_definition, const float3& a_worldOrigin, uint32_t a_emitterIndex, uint32_t a_slotBase, uint32_t a_spawnCount) const
{
	// Particle positions stay in absolute world space from here through EmitCS.hlsl and
	// SimulateCS.hlsl; only the consumers, RenderVS.hlsl and CullCS.hlsl, subtract the
	// camera position to reach the camera relative space CameraView consumes. That
	// position is our own per frame constant (PerFrameData::cameraPosAdjust,
	// register(b1)), filled from Util::GetEyePosition() rather than
	// FrameBuffer::CameraPosAdjust out of register(b12) or the frameBufferCached
	// snapshot: neither of those reliably holds the active camera's position when this
	// draw runs (register(b12) is not guaranteed bound for the vertex stage and the
	// cache can lag behind the last per frame upload). That is the shipping default: the
	// panel's Camera Origin probe can put either of the other two here while it is set,
	// so the two rejected sources can be compared against the shipping one in game
	// (docs/particle-emission-pool.md section 17). The origin therefore arrives here
	// in absolute world space - the INI Shape/Position, or the player's reference
	// position while FollowPlayer is on, resolved by ResolveWorldOrigin() - and is
	// uploaded as is. Keeping the whole simulation in world space is what keeps a moving
	// camera from dragging the particles with it (docs/particle-emission-pool.md
	// section 4.2).
	const float3 worldOrigin = a_worldOrigin;

	// One shot diagnostic (docs/PLAN.md section 23.1): a single run shows the world
	// space origin the emission interpolates from, the camera the shaders subtract, the
	// camera relative origin the pipeline actually consumes, and the pool slot range
	// this emitter owns. render is the number that decides whether the source sits on
	// the player or collapses onto the camera: a metre or so means the player, a few
	// centimetres means the eye.
	static bool loggedOriginSpace = false;
	if (!loggedOriginSpace) {
		loggedOriginSpace = true;
		// The eye position is the value now uploaded to PerFrameData::cameraPosAdjust, so
		// it is what RenderVS.hlsl (and CullCS.hlsl) subtract; the frame buffer cache is
		// logged next to it because the two disagreeing under third person / TFC is
		// exactly the failure this diagnostic exists to expose (docs/PLAN.md section
		// 28.1). render is the number that decides whether the source sits on the player
		// or collapses onto the camera: a metre or so means the player, a few centimetres
		// means the eye.
		const RE::NiPoint3 eye = Util::GetEyePosition();
		const auto& cached = globals::game::frameBufferCached.GetCameraPosAdjust();
		const float3 renderOrigin = worldOrigin - float3(eye.x, eye.y, eye.z);

		logger::info("[GPU Particles] Origin: followPlayer={} world=({}, {}, {}) eye=({}, {}, {}) cachedCamera=({}, {}, {}) render=({}, {}, {}) previous=({}, {}, {}) spawnCount={} slotBase={}",
			settings.FollowPlayer,
			worldOrigin.x, worldOrigin.y, worldOrigin.z,
			eye.x, eye.y, eye.z,
			cached.x, cached.y, cached.z,
			renderOrigin.x, renderOrigin.y, renderOrigin.z,
			a_definition.previousWorldPosition.x, a_definition.previousWorldPosition.y, a_definition.previousWorldPosition.z,
			a_spawnCount, a_slotBase);
	}

	EmitterData data{};
	data.position = a_worldOrigin;
	data.radius = a_definition.radius;
	data.direction = a_definition.direction;
	data.spread = a_definition.spread;
	data.gravity = a_definition.gravity;

	// Attached emitters can inherit the node's orientation, which is what the engine's own
	// particle systems do by construction: the system is a child node, so its "forward" is the
	// parent's. Only the rotation is applied - the node's scale is not part of an orientation,
	// and applying it to gravity would turn a stretched parent into an acceleration change.
	// The direction is re-normalised because a node with a non-uniform or mirrored basis would
	// otherwise change the emission cone; gravity keeps its magnitude and only turns.
	if (a_definition.attachNode && a_definition.attachRotateDirection) {
		const RE::NiMatrix3& rotation = a_definition.attachNode->world.rotate;
		const auto rotate = [&rotation](const float3& a_vector) {
			const RE::NiPoint3 rotated = rotation * RE::NiPoint3(a_vector.x, a_vector.y, a_vector.z);
			return float3(rotated.x, rotated.y, rotated.z);
		};

		const float3 rotatedDirection = rotate(a_definition.direction);
		const float directionLength = rotatedDirection.Length();
		data.direction = directionLength > 1e-6f ? rotatedDirection / directionLength : a_definition.direction;
		data.gravity = rotate(a_definition.gravity);
	}
	data.spawnRate = a_definition.spawnRate;
	data.lifeMin = a_definition.lifeMin;
	data.lifeMax = a_definition.lifeMax;
	data.softness = a_definition.softness;
	data.softenNearFade = a_definition.softenNearFade;
	for (uint32_t i = 0; i < 4; i++) {
		// The shader only reads .x of each size key, and the global scale is
		// applied here so the INI stays in plain world units.
		data.sizeKeys[i] = float4(a_definition.sizeKeys[i] * settings.Scale, 0.0f, 0.0f, 0.0f);
		data.colorKeys[i] = a_definition.colorKeys[i];
	}
	data.sizeKeys[0].y = a_definition.sizeJitter ? std::clamp(a_definition.sizeJitterRange, 0.0f, 0.99f) : 0.0f;
	data.speedMinMax = float2(a_definition.speedMin, a_definition.speedMax);
	// The GPU only cares about the slots this emitter actually owns, which is the
	// quota the first come, first served pass in LoadEmitters() assigned, not the raw
	// INI request. SimulateCS.hlsl uses it as the upper bound of this emitter's slot
	// range, so a starved emitter cannot spill into the next one's region.
	data.maxParticles = a_definition.quota;
	// Pool bookkeeping. The CPU owns the slot ranges and this frame's spawn count,
	// the shaders only read them back off this block: slotBase and emitterIndex
	// address the emitter's slice of the pool and of the freelist, while
	// maxSpawnPerFrame and spawnCount bound what EmitCS.hlsl spawns.
	data.prevPosition = a_definition.previousWorldPosition;
	data.spawnRateDistance = a_definition.spawnRateDistance;
	data.slotBase = a_slotBase;
	data.maxSpawnPerFrame = a_definition.maxSpawnPerFrame;
	data.spawnCount = a_spawnCount;
	data.emitterIndex = a_emitterIndex;
	// Shape block, field for field the same order GPUParticles.hlsli declares and the
	// offset asserts in GPUParticles.h pin down. The values are already in this
	// emitter's local frame; EmitCS.hlsl derives the basis from direction.
	data.halfExtents = a_definition.shape.halfExtents;
	data.shapeHeight = a_definition.shape.height;
	data.shapeScale = a_definition.shape.scale;
	data.shapeJitter = a_definition.shape.jitter;
	data.shapeType = static_cast<uint32_t>(a_definition.shape.type);
	data.shapeMode = a_definition.shape.mode;
	data.surfaceBias = a_definition.shape.surfaceBias;
	data.pointCount = a_definition.shape.pointCount;
	// Each emitter owns its own texture entry. The index is the slice of the texture
	// array the pixel shader samples for this emitter's particles, so it is a real per
	// emitter identity rather than "only emitter 0 has one".
	data.textureIndex = a_definition.textureIndex;
	// Render group bookkeeping. x is the first entry this emitter owns inside its
	// render group's sorted list: the sort passes offset their array accesses with
	// it, which is what lets several emitters share one histogram and one set of per
	// bin counters, and therefore lets a whole group be sorted as one list
	// (docs/design/depth-sorting.md).
	//
	// The base is the first entry this emitter owns inside its group's list:
	// the sort passes offset their array accesses with it, which is what lets
	// several emitters share one histogram and one set of per bin counters,
	// and therefore lets a whole group be sorted as one list
	// (docs/design/depth-sorting.md).
	const uint32_t sortEntries = EmitterSortEntryCount(a_definition);
	const uint32_t crossPlanes = a_definition.renderMode == RenderMode::CrossBillboard ? std::max(1u, a_definition.cross.planeCount) : 0u;
	data.groupParams = uint4(a_definition.groupEntryBase, sortEntries, crossPlanes, kMaxSortPrimitives);
	return data;
}

/**
 * @brief Whether this emitter's sprites are tested against the scene depth.
 * @details The per emitter decision: [Emitter] DepthTest = On / Off override the
 * panel's master toggle, Inherit follows it. The answer decides which depth state
 * the draw binds, and therefore which render group the emitter belongs to.
 */
bool GPUParticles::EmitterOccluded(const EmitterDefinition& a_definition) const
{
	switch (a_definition.depthTest) {
	case DepthTest::On:
		return true;
	case DepthTest::Off:
		return false;
	case DepthTest::Inherit:
	default:
		return settings.DepthOcclusion;
	}
}

uint32_t GPUParticles::EmitterSortEntryCount(const EmitterDefinition& a_definition) const
{
	if (a_definition.renderMode == RenderMode::Ribbon) {
		return a_definition.ribbonDense < ribbonRuntime.flows.size() ?
			ribbonRuntime.flows[a_definition.ribbonDense].data.ranges.y * a_definition.ribbon.subdivisions :
			0u;
	}
	if (a_definition.renderMode == RenderMode::CrossBillboard) {
		const uint64_t expanded = uint64_t(a_definition.quota) * std::max(1u, a_definition.cross.planeCount);
		return static_cast<uint32_t>(std::min<uint64_t>(expanded, kMaxSortPrimitives));
	}
	return a_definition.quota;
}

/**
 * @brief Rebuilds the render groups from the current emitters.
 * @details Additive, Alpha, Premultiplied and Premult all resolve to the unified PMA blend state.
 * There is one sorted group per effective depth state. All its emitters share
 * a histogram and a sorted list, with groupEntryBase locating each input range.
 * Phase 2 expands CrossBillboard into per-plane VisiblePrimitive entries so planeBudget stays 1.
 * Opaque and Volume keep their separate draw paths.
 */
void GPUParticles::BuildRenderGroups()
{
	renderGroups.clear();

	for (size_t index = 0; index < emitters.size(); ++index) {
		auto& emitter = emitters[index];
		emitter.groupEntryBase = 0;
		if (!IsUnifiedSortedEmitter(emitter))
			continue;
		const bool ribbon = emitter.renderMode == RenderMode::Ribbon;
		if (ribbon && (!ribbonConsumer.ready || !settings.DepthSort || !sortBuildCS || !sortHistogramCS || !sortScanCS || !sortScatterCS || !renderPS || !premultipliedBlendState || emitter.ribbonDense >= ribbonRuntime.flows.size()))
			continue;
		const uint32_t entries = EmitterSortEntryCount(emitter);
		if (entries == 0 ||
			(emitter.renderMode == RenderMode::Mesh && (!MeshReady(static_cast<uint32_t>(index)) || !meshRuntime->groupAdmission || !settings.DepthSort)) ||
			(emitter.renderMode == RenderMode::CrossBillboard && !CrossReady()))
			continue;

		const bool occlude = EmitterOccluded(emitter);
		const auto group = std::find_if(renderGroups.begin(), renderGroups.end(),
			[occlude](const RenderGroup& candidate) { return candidate.occlude == occlude; });
		RenderGroup& target = group != renderGroups.end() ? *group : renderGroups.emplace_back();
		target.occlude = occlude;

		if (uint64_t(target.totalEntries) + entries > kMaxSortPrimitives) {
			static uint32_t lastWarnFrame = UINT32_MAX;
			const uint32_t currentFrame = globals::state ? globals::state->frameCount : 0u;
			if (lastWarnFrame == UINT32_MAX || currentFrame - lastWarnFrame >= 300u) {
				lastWarnFrame = currentFrame;
				logger::warn("[GPU Particles] Render group primitive budget {} exceeded by emitter '{}' (+{} entries); clamping emitter out of sorted group",
					kMaxSortPrimitives, emitter.name, entries);
			}
			continue;
		}

		// Particle slots, per-plane CrossBillboard primitives and Ribbon segments reserve a contiguous range.
		const uint32_t entryStart = target.totalEntries;
		emitter.groupEntryBase = entryStart;
		target.totalEntries += entries;
		if (!ribbon) {
			GPUParticlesBatch::SortWorkSpan span{};
			span.entryStart = entryStart;
			span.entryEnd = target.totalEntries;
			span.slotBase = emitter.slotBase;
			span.maxParticles = emitter.quota;
			span.crossPlanes = emitter.renderMode == RenderMode::CrossBillboard ? std::max(1u, emitter.cross.planeCount) : 0u;
			target.batchedSpans.push_back(span);
		}
		target.planeBudget = 1u;
		target.effectivePlanes += entries;
		target.hasCross = target.hasCross || emitter.renderMode == RenderMode::CrossBillboard;
		target.hasRibbon = target.hasRibbon || ribbon;
		target.hasMesh = target.hasMesh || emitter.renderMode == RenderMode::Mesh;
		target.meshTriangles += uint64_t(entries) * (emitter.renderMode == RenderMode::Mesh ? meshRuntime->drawRows[index].y : 2u);
		target.emitters.push_back(static_cast<uint32_t>(index));
	}

	// Merge dynamic runtime instances into unified sorted render groups (Billboard, CrossBillboard, transparent Mesh, Ribbon).
	for (const auto& participant : dynamicRenderParticipants) {
		if (participant.renderMode == static_cast<uint32_t>(RenderMode::Volume) || participant.isOpaque)
			continue;
		const bool isRibbon = participant.renderMode == static_cast<uint32_t>(RenderMode::Ribbon);
		const bool isHistoryRibbon = isRibbon && ribbonConsumer.ready &&
			participant.ribbonDense < ribbonRuntime.flows.size() &&
			ribbonRuntime.flows[participant.ribbonDense].data.mode.x == 0u &&
			participant.ribbonEntries > 0u;
		if (!isHistoryRibbon && (participant.quota == 0 || participant.slotBase == UINT32_MAX))
			continue;
		if (isRibbon && (!ribbonConsumer.ready || participant.ribbonDense >= ribbonRuntime.flows.size() || participant.ribbonEntries == 0u))
			continue;
		const bool isCross = participant.crossPlanes > 0u && participant.sidecarSlabBase != GPUParticlesBatch::kSlabMetaNoSidecar && CrossReady();
		if (participant.renderMode == static_cast<uint32_t>(RenderMode::CrossBillboard) && !isCross)
			continue;
		const bool isMesh = participant.renderMode == static_cast<uint32_t>(RenderMode::Mesh) &&
			participant.meshTriangles > 0u &&
			participant.sidecarSlabBase != GPUParticlesBatch::kSlabMetaNoSidecar &&
			MeshReady(participant.presetEmitterIndex);
		if (participant.renderMode == static_cast<uint32_t>(RenderMode::Mesh) && !isMesh)
			continue;
		const uint32_t entries = isRibbon
			? participant.ribbonEntries
			: (isCross
				? static_cast<uint32_t>(std::min<uint64_t>(uint64_t(participant.quota) * participant.crossPlanes, kMaxSortPrimitives))
				: participant.quota);
		if (entries == 0)
			continue;
		const auto group = std::find_if(renderGroups.begin(), renderGroups.end(),
			[occlude = participant.occlude](const RenderGroup& candidate) {
				return candidate.occlude == occlude;
			});
		RenderGroup& target = group != renderGroups.end() ? *group : renderGroups.emplace_back();
		target.occlude = participant.occlude;

		if (uint64_t(target.totalEntries) + entries > kMaxSortPrimitives) {
			static uint32_t lastDynWarnFrame = UINT32_MAX;
			const uint32_t currentFrame = globals::state ? globals::state->frameCount : 0u;
			if (lastDynWarnFrame == UINT32_MAX || currentFrame - lastDynWarnFrame >= 300u) {
				lastDynWarnFrame = currentFrame;
				logger::warn("[GPU Particles] Render group primitive budget {} exceeded by dynamic instance {} (+{} entries); skipping",
					kMaxSortPrimitives, participant.globalInstanceId, entries);
			}
			continue;
		}
		const uint64_t triAdd = uint64_t(entries) * (isMesh ? participant.meshTriangles : 2u);
		if ((target.hasMesh || isMesh) && meshRuntime &&
			(target.totalEntries + entries > meshRuntime->bridgeEntries ||
			 target.meshTriangles + triAdd > meshRuntime->bridgeTriangles)) {
			static uint32_t lastMeshBudgetWarnFrame = UINT32_MAX;
			const uint32_t currentFrame = globals::state ? globals::state->frameCount : 0u;
			if (lastMeshBudgetWarnFrame == UINT32_MAX || currentFrame - lastMeshBudgetWarnFrame >= 300u) {
				lastMeshBudgetWarnFrame = currentFrame;
				logger::warn("[GPU Particles] Dynamic instance {} skipped by Mesh bridge budget: entries={}/{} triAdd={} tri={}/{}",
					participant.globalInstanceId, target.totalEntries + entries, meshRuntime->bridgeEntries,
					triAdd, target.meshTriangles + triAdd, meshRuntime->bridgeTriangles);
			}
			continue;
		}

		if (isRibbon) {
			const uint32_t dynIdx = participant.ribbonDense - ribbonRuntime.staticFlowCount;
			if (dynIdx < ribbonRuntime.dynamicBindings.size())
				ribbonRuntime.dynamicBindings[dynIdx].groupEntryBase = target.totalEntries;
			target.dynamicRibbonSpans.push_back({ participant.ribbonDense, target.totalEntries, entries, participant.globalInstanceId });
			target.totalEntries += entries;
			target.planeBudget = 1u;
			target.effectivePlanes += entries;
			target.hasRibbon = true;
			target.meshTriangles += triAdd;
			target.hasDynamic = true;
		} else {
			GPUParticlesBatch::SortWorkSpan span{};
			span.entryStart = target.totalEntries;
			span.entryEnd = target.totalEntries + entries;
			span.slotBase = participant.slotBase;
			span.maxParticles = participant.quota;
			span.crossPlanes = isCross ? participant.crossPlanes : 0u;
			target.totalEntries = span.entryEnd;
			target.batchedSpans.push_back(span);
			target.planeBudget = 1u;
			target.effectivePlanes += entries;
			target.hasCross = target.hasCross || isCross;
			target.hasMesh = target.hasMesh || isMesh;
			target.meshTriangles += triAdd;
			target.hasDynamic = true;
		}
	}
}

/**
 * @brief Fills camera-independent per-emitter physical/material render data.
 * @details The grouped draw has no per emitter constant buffer to bind, so the
 * vertex shader reads the emitter's curves out of this buffer and the pixel shader
 * reads the sprite's slice and the soft particle distances out of it. Both look the
 * emitter up by the index the particle carries, which is why the buffer is indexed
 * by emitter and not by anything that changes during the frame.
 *
 * The values are the ones the emitter block carries, so the grouped draw and the
 * per emitter draw draw the same sprite.
 *
 * Lighting remains zero here. The late uploader supplements lightParams from its
 * actual lighting frame; Early physical consumers never invent light availability.
 */
void GPUParticles::BuildEmitterRenderData()
{
	const uint32_t count = static_cast<uint32_t>(emitters.size());
	emitterRenderDataScratch.assign(count, EmitterRenderData{});
	for (uint32_t index = 0; index < count; ++index) {
		const auto& definition = emitters[index];
		auto& data = emitterRenderDataScratch[index];
		for (uint32_t key = 0; key < 4; ++key) {
			data.sizeKeys[key] = float4(definition.sizeKeys[key] * settings.Scale, 0.0f, 0.0f, 0.0f);
			data.colorKeys[key] = definition.colorKeys[key];
		}
		data.position = float4(definition.previousWorldPosition.x, definition.previousWorldPosition.y, definition.previousWorldPosition.z, 0.0f);
		data.softParams = float4(definition.softness, definition.softenNearFade, 0.0f, 0.0f);
		data.slotParams = uint4(definition.textureIndex, index, definition.slotBase, definition.quota);
		data.uvScale = float4(definition.uvScale.x, definition.uvScale.y, 0.0f, 0.0f);
		data.lightParams = float4(0.0f, 0.0f,
			EmitterDefinition::PackLightControlPayload(
				definition.sceneLight.receiveParticleLights,
				definition.sceneLight.lightCacheMode,
				definition.sceneLight.emitLight,
				definition.renderMode == RenderMode::Mesh,
				definition.litAmount > 0.0f,
				definition.sceneLight.receiveLightMask),
			0.0f);
		const auto& material = definition.material;
		data.materialBaseOpacity = float4(material.baseColor[0], material.baseColor[1], material.baseColor[2], material.opacity);
		data.materialEmission = float4(material.emissionColor[0], material.emissionColor[1], material.emissionColor[2], material.emissionStrength);
		data.materialParams = float4(material.opticalDepth,
			static_cast<float>(GPUParticlesMaterial::SourceFlags(material, definition.textureIndex != kNoTexture)),
			definition.additivity, definition.sceneLight.dirWrap);
		const auto& indices = definition.materialTextureIndices;
		data.materialTextureIndices = uint4(indices[0], indices[1], indices[2], indices[3]);
	}
}

bool GPUParticles::QueryPhysicalFrame(uint32_t a_frame, FrameState& a_result) const
{
	if (QueryFrameState(a_frame, true, a_result)) return true;
	// SourceHistory can publish geometry while the main pool is deliberately empty.
	// It does not authorize a fake particle SRV or bypass the Early-only gate.
	RibbonFrameState ribbon;
	if (bufferCapacity != 0 || updatedSlotCount != 0 || !QueryRibbonFrameState(a_frame, ribbon)) return false;
	a_result.frame = ribbon.frame;
	a_result.generation = ribbon.mainGeneration;
	a_result.phase = GPUParticlesFrame::Phase::Early;
	a_result.advanced = frameLifecycle.Advanced();
	return true;
}

void GPUParticles::PreparePhysicalInputs()
{
	physicalInputs = {};
	FrameState state;
	if (!globals::state || !QueryPhysicalFrame(globals::state->frameCount, state) || emitters.empty() ||
		emitters.size() > std::numeric_limits<uint32_t>::max() / sizeof(EmitterRenderData)) return;
	try {
		std::vector<GPUParticlesVolume::Assets::Request> requests;
		const bool wantsTransmittance = settings.DirectionalTransmittance || transmittanceMode != GPUParticlesTransmittance::Mode::Off;
		bool wantsSurface = false;
		for (uint32_t index = 0; index < emitters.size(); ++index) {
			const auto& definition = emitters[index];
			if (definition.volume && definition.quota > 0)
				requests.push_back({ definition.volumeAsset, index, definition.slotBase, definition.quota, EmitterOccluded(definition) });
			if (wantsTransmittance && !definition.volume &&
				definition.additivity < 0.999f &&
				GPUParticlesShadows::Classify(definition.castShadows, definition.volume, definition.renderMode == RenderMode::Mesh,
					definition.blendMode == BlendMode::Opaque) == GPUParticlesShadows::Route::Transmittance &&
				(definition.quota || definition.renderMode == RenderMode::Ribbon) &&
				(definition.material.opticalDepth > 0 || definition.materialTextureIndices[2] != kNoTexture))
				wantsSurface = true;
		}
		for (const auto& participant : dynamicRenderParticipants) {
			if (participant.quota == 0 || participant.slotBase == UINT32_MAX || participant.presetEmitterIndex >= emitters.size())
				continue;
			const auto& definition = emitters[participant.presetEmitterIndex];
			if (definition.volume)
				requests.push_back({ definition.volumeAsset, participant.globalInstanceId, participant.slotBase, participant.quota, participant.occlude });
			if (wantsTransmittance && !definition.volume &&
				definition.additivity < 0.999f &&
				GPUParticlesShadows::Classify(definition.castShadows, definition.volume, definition.renderMode == RenderMode::Mesh,
					definition.blendMode == BlendMode::Opaque) == GPUParticlesShadows::Route::Transmittance &&
				(participant.quota > 0 || (definition.renderMode == RenderMode::Ribbon && participant.ribbonDense < ribbonRuntime.flows.size())) &&
				(definition.material.opticalDepth > 0 || definition.materialTextureIndices[2] != kNoTexture))
				wantsSurface = true;
		}
		GPUParticlesVolume::Assets::Snapshot assets;
		if (!requests.empty()) {
			try {
				assets = volumeRenderer.assets.Prepare(globals::d3d::device, globals::d3d::context, requests);
			} catch (...) {
				// Surface casts do not require a density atlas or a successful Volume metadata upload.
			}
		}
		if ((!assets.density || !assets.metadata || !assets.count) && !wantsSurface) return;
		BuildEmitterRenderData();
		const auto count = static_cast<uint32_t>(emitterRenderDataScratch.size());
		if (!GPUParticlesBatch::EnsureDynamicStructuredBuffer<EmitterRenderData>(
				physicalMaterialBuffer, physicalMaterialCapacity, count, "GPUParticles::PhysicalMaterials", 1u, true))
			return;
		GPUParticlesBatch::UploadDynamicStructuredBuffer<EmitterRenderData>(
			*physicalMaterialBuffer,
			std::span<const EmitterRenderData>(emitterRenderDataScratch.data(), count),
			GPUParticlesBatch::DynamicTailPolicy::LeaveUninitialized);
		physicalMaterialScratch = emitterRenderDataScratch;
		PhysicalInputs prepared;
		prepared.frame = state.frame; prepared.particleGeneration = state.generation;
		prepared.materialGeneration = ++physicalMaterialGeneration;
		prepared.assets = std::move(assets);
		prepared.materials.copy_from(physicalMaterialBuffer->srv.get());
		if (emitterTextureArray) prepared.preparedTextures = emitterTextureArray->srv;
		for (uint32_t i = 0; i < 4; ++i)
			if (materialTextureArrays[i]) prepared.materialTextures[i] = materialTextureArrays[i]->srv;
		prepared.emitterCount = count; prepared.useTextureColor = settings.UseTextureColor;
		physicalInputs = std::move(prepared);
	} catch (...) {
		// Consumer preparation failure cannot revoke the successful core update or sprites.
		physicalInputs = {}; physicalMaterialBuffer = nullptr; physicalMaterialCapacity = 0;
	}
}

bool GPUParticles::QueryPhysicalInputs(uint32_t a_frame, PhysicalInputs& a_result) const
{
	a_result = {};
	FrameState state;
	if (!QueryPhysicalFrame(a_frame, state) || physicalInputs.frame != a_frame ||
		physicalInputs.particleGeneration != state.generation || !physicalInputs.materials ||
		(physicalInputs.assets.count && !volumeRenderer.assets.IsCurrent(physicalInputs.assets))) return false;
	a_result = physicalInputs;
	return true;
}

bool GPUParticles::IsPhysicalInputsCurrent(const PhysicalInputs& inputs) const
{
	PhysicalInputs current;
	return QueryPhysicalInputs(inputs.frame, current) && inputs.particleGeneration == current.particleGeneration &&
		inputs.materialGeneration == current.materialGeneration && inputs.assets.generation == current.assets.generation &&
		inputs.assets.density.Get() == current.assets.density.Get() && inputs.assets.metadata.Get() == current.assets.metadata.Get() &&
		inputs.materials.get() == current.materials.get();
}

void GPUParticles::UpdateSlabMetaTable()
{
	if (!globals::d3d::device)
		return;

	const uint32_t poolSlots = std::max(bufferCapacity, GetParticleCapacity());
	const uint32_t pageCount = (poolSlots + GPUParticlesBatch::kSlabMetaPageSlots - 1u) / GPUParticlesBatch::kSlabMetaPageSlots;
	if (pageCount == 0)
		return;

	slabMetaScratch.assign(pageCount, GPUParticlesBatch::SlabMetaEntry{});

	auto stampPages = [&](uint32_t a_slotBase, uint32_t a_quota, uint32_t a_instanceId, uint32_t a_renderMode, uint32_t a_sidecarBase, uint32_t a_flags) {
		if (a_quota == 0 || a_slotBase >= poolSlots)
			return;
		const uint32_t firstPage = a_slotBase / GPUParticlesBatch::kSlabMetaPageSlots;
		const uint32_t endSlot = std::min(poolSlots, a_slotBase + a_quota);
		const uint32_t endPage = (endSlot + GPUParticlesBatch::kSlabMetaPageSlots - 1u) / GPUParticlesBatch::kSlabMetaPageSlots;
		for (uint32_t page = firstPage; page < endPage && page < pageCount; ++page) {
			auto& entry = slabMetaScratch[page];
			entry.instanceId = a_instanceId;
			entry.sidecarSlabBase = a_sidecarBase == GPUParticlesBatch::kSlabMetaNoSidecar
				? GPUParticlesBatch::kSlabMetaNoSidecar
				: a_sidecarBase + (page - firstPage) * GPUParticlesBatch::kSlabMetaPageSlots;
			entry.renderMode = a_renderMode;
			entry.flags = a_flags;
		}
	};

	for (uint32_t i = 0; i < static_cast<uint32_t>(emitters.size()); ++i) {
		const auto& e = emitters[i];
		const uint32_t flags = GPUParticlesBatch::kSlabMetaFlagActive |
			(EmitterOccluded(e) ? GPUParticlesBatch::kSlabMetaFlagOcclude : 0u);
		uint32_t sidecarBase = GPUParticlesBatch::kSlabMetaNoSidecar;
		if (e.renderMode == RenderMode::CrossBillboard) {
			sidecarBase = e.crossAuxiliaryBase;
		} else if (e.renderMode == RenderMode::Mesh && meshRuntime && meshRuntime->committed && meshRuntime->states) {
			for (const auto& alloc : meshRuntime->states->Plan().allocations) {
				if (alloc.main.emitterIndex == i) {
					sidecarBase = alloc.auxiliaryBase;
					break;
				}
			}
		}
		stampPages(e.slotBase, e.quota, i, static_cast<uint32_t>(e.renderMode), sidecarBase, flags);
	}

	for (const auto& p : dynamicRenderParticipants) {
		const uint32_t flags = (p.draining ? GPUParticlesBatch::kSlabMetaFlagDraining : GPUParticlesBatch::kSlabMetaFlagActive) |
			(p.occlude ? GPUParticlesBatch::kSlabMetaFlagOcclude : 0u);
		stampPages(p.slotBase, p.quota, p.globalInstanceId, p.renderMode, p.sidecarSlabBase, flags);
	}

	try {
		if (!GPUParticlesBatch::EnsureDynamicStructuredBuffer<GPUParticlesBatch::SlabMetaEntry>(
				slabMetaBuffer, slabMetaCapacity, pageCount, "GPUParticles::SlabMetaTable", 256u))
			return;
		GPUParticlesBatch::UploadDynamicStructuredBuffer<GPUParticlesBatch::SlabMetaEntry>(
			*slabMetaBuffer,
			std::span<const GPUParticlesBatch::SlabMetaEntry>(slabMetaScratch),
			GPUParticlesBatch::DynamicTailPolicy::ZeroUnused);
	} catch (const std::exception& e) {
		logger::warn("[GPU Particles] SlabMetaTable upload failed: {}", e.what());
	}
}

void GPUParticles::UploadEmitterRenderData(const ParticleLighting::Frame& frame)
{
	const uint32_t staticCount = static_cast<uint32_t>(emitters.size());
	const uint32_t dynamicCount = static_cast<uint32_t>(dynamicRenderDataScratch.size());
	const uint32_t totalCount = staticCount + dynamicCount;
	if (totalCount == 0)
		return;

	try {
		if (!GPUParticlesBatch::EnsureDynamicStructuredBuffer<EmitterRenderData>(
				emitterRenderDataBuffer, renderDataCapacity, totalCount, "GPUParticles::EmitterRenderData")) {
			emitterRenderDataBuffer = nullptr;
			renderDataCapacity = 0;
			return;
		}
	} catch (const std::exception& e) {
		logger::error("[GPU Particles] The emitter render data buffer could not be created ({}); the particles are not drawn", e.what());
		emitterRenderDataBuffer = nullptr;
		renderDataCapacity = 0;
		return;
	}

	PhysicalInputs prepared;
	if (staticCount > 0 && globals::state && QueryPhysicalInputs(globals::state->frameCount, prepared) && physicalMaterialScratch.size() == staticCount) {
		emitterRenderDataScratch.resize(totalCount, EmitterRenderData{});
		std::copy(physicalMaterialScratch.begin(), physicalMaterialScratch.end(), emitterRenderDataScratch.begin());
	} else {
		BuildEmitterRenderData();
		emitterRenderDataScratch.resize(totalCount, EmitterRenderData{});
	}

	for (uint32_t index = 0; index < staticCount; ++index) {
		const auto& definition = emitters[index];
		const uint32_t localAtlasSlotPlusOne = index < instanceLocalAtlasSlotPlusOne.size() ? instanceLocalAtlasSlotPlusOne[index] : 0u;
		emitterRenderDataScratch[index].lightParams = float4(
			frame.EffectiveLit(definition.litAmount),
			frame.directionalShadow.available ? 1.0f : 0.0f,
			EmitterDefinition::PackLightControlPayload(
				definition.sceneLight.receiveParticleLights,
				definition.sceneLight.lightCacheMode,
				definition.sceneLight.emitLight,
				definition.renderMode == RenderMode::Mesh,
				definition.litAmount > 0.0f,
				definition.sceneLight.receiveLightMask,
				localAtlasSlotPlusOne),
			0.0f);
		emitterRenderDataScratch[index].materialParams.w = definition.sceneLight.dirWrap;
	}
	for (uint32_t slot = 0; slot < dynamicCount; ++slot) {
		emitterRenderDataScratch[staticCount + slot] = dynamicRenderDataScratch[slot];
	}
	for (const auto& participant : dynamicRenderParticipants) {
		if (participant.globalInstanceId < totalCount) {
			const uint32_t localAtlasSlotPlusOne = participant.globalInstanceId < instanceLocalAtlasSlotPlusOne.size() ?
				instanceLocalAtlasSlotPlusOne[participant.globalInstanceId] : 0u;
			emitterRenderDataScratch[participant.globalInstanceId].lightParams = float4(
				frame.EffectiveLit(participant.litAmount),
				frame.directionalShadow.available ? 1.0f : 0.0f,
				EmitterDefinition::PackLightControlPayload(
					participant.receiveParticleLights,
					participant.lightCacheMode,
					participant.emitsLight,
					participant.renderMode == static_cast<uint32_t>(RenderMode::Mesh),
					participant.litAmount > 0.0f,
					participant.receiveLightMask,
					localAtlasSlotPlusOne),
				0.0f);
			emitterRenderDataScratch[participant.globalInstanceId].materialParams.w = participant.dirWrap;
		}
	}

	try {
		GPUParticlesBatch::UploadDynamicStructuredBuffer<EmitterRenderData>(
			*emitterRenderDataBuffer,
			std::span<const EmitterRenderData>(emitterRenderDataScratch.data(), totalCount),
			GPUParticlesBatch::DynamicTailPolicy::ZeroUnused);
	} catch (const std::exception& e) {
		logger::error("[GPU Particles] The emitter render data could not be uploaded ({}); the alpha and premultiplied emitters draw additively instead", e.what());
		emitterRenderDataBuffer = nullptr;
		renderDataCapacity = 0;
	}

	UpdateSlabMetaTable();
}

bool GPUParticles::ResolveCameraMatrices(PerFrameData& a_frame, float3& a_cameraPosAdjustOut, float3& a_cameraPosAdjustEngineOut, MatrixSource& a_sourceOut)
{
	// The matrices this draw projects with, taken from the engine's per frame buffer **read live**
	// and copied, never derived (docs/issues/camera-space-saga.md section 39.11). Every derived
	// variant tried in the previous round was wrong in its own way and each one is worth naming so
	// it is not reintroduced:
	//
	//   * inverting CameraProjUnjitteredInverse degenerates. The engine stores the unjittered
	//     projection ONLY as that inverse - its diagonal is the reciprocal of the projection's
	//     (0.8391 / 0.47199 = 1/1.19175, 1/2.11867) - so inverting it again produced a matrix that
	//     collapsed the cloud to a single point: with world == camera the particle sits at zero in
	//     view space and still drew, while the same cloud 319 units away vanished entirely;
	//   * rebuilding the projection from NiCamera::viewFrustum has the wrong units: fRight-fLeft
	//     and fTop-fBottom are not the aspect ratio and the field of view, so the projection scale
	//     was off by a large factor and the cloud landed far below the scene;
	//   * row normalising a view matrix is exact for the rotation, but normalising a **projection**
	//     destroys it, so the two matrices must not be treated the same way - which is also why
	//     CameraViewProj is uploaded as the engine's own product instead of being re-multiplied.
	MatrixSource used = MatrixSource::CachedPair;

	// The engine's per frame data comes from the CPU side mirror CS keeps of it -
	// globals::game::frameBufferCached, refreshed on every unmap of the engine's per
	// frame buffer - and NOT from a staging read back of the GPU buffer.
	//
	// The read back was the reference source while the matrix question was still open
	// (docs/issues/camera-space-saga.md section 39.11): it is the only way to see the
	// bytes the engine actually uploaded, and nothing derived from them will do. But it
	// is a CPU-GPU sync - the map right after the copy waits for the GPU to reach that
	// point in the queue - and it ran EVERY frame, which is what the sustained frame
	// drop was. The mirror holds the same bytes (it is a copy of the very data the
	// engine unmapped into that buffer), so it answers the same question without the
	// wait. Section 39.12 already measured the two against each other: they agreed.
	//
	// Copied verbatim - no row normalisation, no inverse, no rebuild. Normalisation was tried
	// and is wrong: it only looks like a no-op while a row already happens to be unit length.
	// A view rotation whose rows carry a pitch is not unit length, and normalising it silently
	// flattens the view. The measured pixels pinned this down (docs/issues/camera-space-saga.md
	// section 39.13): the view space position recovered from DIAGV matched the correct one in
	// its forward component and disagreed in the lateral ones, i.e. the rotation was wrong while
	// the depth was right.
	const globals::FrameBuffer& engine = globals::game::frameBufferCached.data;

	if (HasUsableProjection(reinterpret_cast<const float*>(&engine.CameraView), reinterpret_cast<const float*>(&engine.CameraProj))) {
		a_frame.cameraView = ToMatrix(reinterpret_cast<const float*>(&engine.CameraView));
		a_frame.cameraProj = ToMatrix(reinterpret_cast<const float*>(&engine.CameraProj));
		a_frame.cameraViewProj = ToMatrix(reinterpret_cast<const float*>(&engine.CameraViewProj));
		a_frame.cameraViewInverse = ToMatrix(reinterpret_cast<const float*>(&engine.CameraViewInverse));
		a_cameraPosAdjustEngineOut = float3(engine.CameraPosAdjust.x, engine.CameraPosAdjust.y, engine.CameraPosAdjust.z);
	} else {
		// The mirror is still empty: the engine has not unmapped into the per frame buffer
		// yet. That is the one case the mirror cannot answer, and also the one case where
		// reading the buffer back is worth its stall.
		globals::FrameBuffer live{};
		if (ReadEnginePerFrameBuffer(live)) {
			a_frame.cameraView = ToMatrix(reinterpret_cast<const float*>(&live.CameraView));
			a_frame.cameraProj = ToMatrix(reinterpret_cast<const float*>(&live.CameraProj));
			a_frame.cameraViewProj = ToMatrix(reinterpret_cast<const float*>(&live.CameraViewProj));
			a_frame.cameraViewInverse = ToMatrix(reinterpret_cast<const float*>(&live.CameraViewInverse));
			a_cameraPosAdjustEngineOut = float3(live.CameraPosAdjust.x, live.CameraPosAdjust.y, live.CameraPosAdjust.z);
		} else {
			// Neither the mirror nor a read back produced a camera. The block would carry
			// ZERO matrices and the caller would report them as this frame's valid ones,
			// so the frame is refused here and the caller decides what to do with it: use
			// the last valid block, or skip the draw (docs/issues/camera-space-saga.md).
			logger::warn("[GPU Particles] Neither the CPU side mirror nor a read back produced a camera; the previous frame's matrices are used instead.");
			return false;
		}
	}
	// Which of the two projections the vertex shader uses. Both are already in the block, so this
	// only flips the selector bit - see GPUParticles::kPerFrameFlagTerrainViewProj.
	if (std::clamp(settings.MatrixSourceProbe, 0, static_cast<int>(MatrixSource::TerrainViewProj)) == static_cast<int>(MatrixSource::TerrainViewProj)) {
		a_frame.padding0 |= kPerFrameFlagTerrainViewProj;
		used = MatrixSource::TerrainViewProj;
	} else {
		a_frame.padding0 &= ~kPerFrameFlagTerrainViewProj;
	}

	// CameraPosAdjust stays the shipping source (Util::GetEyePosition(), chosen by the Camera
	// Origin probe) rather than the engine buffer's own copy: section 28 established that the
	// buffer's copy can still be whichever pass uploaded last, and section 30.1 verified the two
	// agree in practice. The engine's value is uploaded alongside so the diagnostic can print both
	// and a disagreement stops being an assumption.
	RE::NiPoint3 origin = Util::GetEyePosition();
	const int originProbe = std::clamp(settings.CameraOriginProbe, 0, static_cast<int>(CameraOriginSource::CameraObject));
	if (originProbe == static_cast<int>(CameraOriginSource::EngineFrameBuffer)) {
		// The same CPU side mirror as the matrices above: the engine's own copy of its
		// camera position, without the read back that used to cost a stall.
		const auto& enginePos = globals::game::frameBufferCached.GetCameraPosAdjust();
		origin.x = enginePos.x;
		origin.y = enginePos.y;
		origin.z = enginePos.z;
	} else if (originProbe == static_cast<int>(CameraOriginSource::CameraObject)) {
		if (RE::NiCamera* camera = RE::Main::WorldRootCamera())
			origin = camera->world.translate;
	}
	a_frame.cameraPosAdjust = float4(origin.x, origin.y, origin.z, 0.0f);
	a_cameraPosAdjustOut = float3(origin.x, origin.y, origin.z);
	a_sourceOut = used;
	return true;
}

bool GPUParticles::NeedsPointShadows() const
{
	return NeedsLegacyPointShadows() || NeedsMeshPointShadows();
}

void GPUParticles::DrawSettings()
{
	// The particle counts at the bottom are read back from the GPU, which costs a stall,
	// so the readback is only requested while this panel is on screen.
	countReadbackRequested = true;

	if (shaderCompilationAttempted && (!renderVS || !renderPS || !simulateCS || !emitCS)) {
		ImGui::TextWrapped(T(TKEY("shader_compilation_failed"), "Particle shader compilation failed. Per-frame retries are suspended; clear the shader cache after correcting the shader files."));
	}

	if (ImGui::Checkbox("Enabled", &settings.Enabled))
		GPUParticlesNativeInputs::Inputs::Get().Invalidate();
	if (ImGui::IsItemHovered())
		ImGui::SetTooltip("Simulate and draw the loaded emitters.");

	if (ImGui::CollapsingHeader("Runtime Control Plane")) {
		ImGui::Text("ControlPlane=%s  Active/Draining=%u  FreeSuperblocks=%u/%u",
			IsControlPlaneReady() ? "Ready" : "NotReady",
			runtimeKernel.ActiveOrDrainingCount(),
			runtimeKernel.Slabs().FreeSuperblockCount(),
			runtimeKernel.Slabs().SuperblockCount());
		{
			std::lock_guard lock(binderMutex);
			ImGui::Text("Binder: Rules=%zu  Dormant=%zu  Active=%zu",
				binderRules.size(), binderScheduler.DormantCount(), binderScheduler.ActiveCount());
		}
		{
			const auto& ct = runtimeKernel.ContactTelemetry();
			ImGui::Text("Tier1Contact=%u/%u  CpuPick=%u  DrainOnly=%u  DowngradedGpu=%u  Rejected=%llu  Preempted=%llu",
				ct.usedSlots, ct.capacitySlots,
				ct.cpuActiveCount, ct.drainOnlyCount, ct.downgradedActiveCount,
				ct.rejectedTotal, ct.preemptedTotal);
			if (ct.eventVersion != 0ull && !ct.lastEventPreset.empty()) {
				ImGui::TextDisabled("LastContactEvent: preset='%s' need=%u free=%u (%s)",
					ct.lastEventPreset.c_str(), ct.lastEventNeed, ct.lastEventAvail,
					ct.lastEventReason ? ct.lastEventReason : "");
			}
			static int bounceSlotsEdit = 256;
			ImGui::SliderInt("Tier-1 Bounce Slots", &bounceSlotsEdit, 0, 1024, "%d slots");
			if (ImGui::IsItemDeactivatedAfterEdit()) {
				settings.DynamicSurfaceBounceSlots = static_cast<uint32_t>(std::clamp(bounceSlotsEdit, 0, 1024));
				particlePoolRebuildPending = true;
			} else if (!ImGui::IsItemActive()) {
				bounceSlotsEdit = static_cast<int>(std::clamp(settings.DynamicSurfaceBounceSlots, 0u, 1024u));
			}
			static const char* const kOverflowPolicyLabels[] = {
				"RejectSpawn",
				"DowngradeToGpu",
				"PreemptThenReject",
				"PreemptThenDowngrade"
			};
			int policyIdx = std::clamp(settings.DynamicCollisionOverflowPolicy, 0, 3);
			if (ImGui::Combo("Collision Overflow Policy", &policyIdx, kOverflowPolicyLabels, IM_ARRAYSIZE(kOverflowPolicyLabels))) {
				settings.DynamicCollisionOverflowPolicy = policyIdx;
				runtimeKernel.SetCollisionOverflowPolicy(static_cast<GPUParticlesKernel::CollisionOverflowPolicy>(policyIdx));
			}
		}
		if (ImGui::Button("Reload Bindings")) {
			LoadBindings();
		}
		if (!emitters.empty()) {
			const auto& presetName = emitters.front().name;
			auto* player = RE::PlayerCharacter::GetSingleton();
			if (ImGui::Button("PlayOneShot @ Player") && player) {
				PapyrusPlayOneShot(presetName, player, "", 1.5f);
			}
			ImGui::SameLine();
			if (ImGui::Button("Attach 'test_fx' @ Player") && player) {
				PapyrusAttach(presetName, player, "", "test_fx");
			}
			ImGui::SameLine();
			if (ImGui::Button("Detach 'test_fx'") && player) {
				PapyrusDetach(player, "test_fx", true);
			}
		}
	}

	ImGui::SliderFloat("Scale", &settings.Scale, 0.1f, 4.0f, "%.2f");
	if (ImGui::IsItemHovered())
		ImGui::SetTooltip("Global size multiplier applied on top of each emitter's own size curve.");

	if (capacityEditValue < 0)
		capacityEditValue = static_cast<int>(GetParticleCapacity());
	ImGui::SliderInt("Particle Capacity", &capacityEditValue, static_cast<int>(kMinParticleCapacity), static_cast<int>(kMaxParticleCapacity), "%d slots");
	if (ImGui::IsItemDeactivatedAfterEdit()) {
		settings.ParticleCapacity = static_cast<uint32_t>(capacityEditValue);
		capacityEditValue = -1;
	}
	if (ImGui::IsItemHovered())
		ImGui::SetTooltip("Slot count of the particle buffer, which caps how many particles an emitter can keep alive. The buffers are rebuilt as soon as the edit settles, so no restart is needed. Ctrl+click the slider to type an exact value, or edit ParticleCapacity in the Community Shaders settings file.");

	{
		int meshPeakMiB = static_cast<int>(std::clamp<uint64_t>(settings.MeshGpuPeakBytes / (1024ull * 1024ull), 512ull, 4096ull));
		ImGui::SliderInt(T(TKEY("mesh_gpu_peak_mb"), "Mesh GPU Peak Budget"), &meshPeakMiB, 512, 4096, "%d MiB");
		if (ImGui::IsItemDeactivatedAfterEdit()) {
			settings.MeshGpuPeakBytes = static_cast<uint64_t>(std::clamp(meshPeakMiB, 512, 4096)) * 1024ull * 1024ull;
		}
		if (auto _tt = Util::HoverTooltipWrapper()) {
			ImGui::Text("%s", T(TKEY("mesh_gpu_peak_mb_tooltip"), "Maximum aggregate GPU memory budget for Mesh particle assets, shadow snapshots, and sort bridges. Takes effect on Reload Emitters."));
		}
	}

	ImGui::SeparatorText(T(TKEY("section_lighting"), "Lighting & Shadows"));

	DrawTransmittanceSettings();
	ImGui::Checkbox(T(TKEY("enable_scene_lighting"), "Particle Scene Lighting"), &settings.EnableParticleSceneLighting);
	if (auto _tt = Util::HoverTooltipWrapper()) {
		ImGui::Text("%s", T(TKEY("enable_scene_lighting_tooltip"), "Injects GPU-simulated particle lights from emitters with [Lighting] EmitLight=true into Light Limit Fix."));
	}
	int maxSceneLights = static_cast<int>(settings.MaxParticleSceneLights);
	if (ImGui::SliderInt(T(TKEY("max_scene_lights"), "Max Particle Scene Lights"), &maxSceneLights, 0, 256)) {
		settings.MaxParticleSceneLights = static_cast<uint32_t>(std::clamp(maxSceneLights, 0, 256));
	}
	ImGui::SliderFloat(T(TKEY("scene_proxy_temporal_weight"), "Scene Light Proxy Temporal Smoothing"), &settings.SceneProxyTemporalWeight, 0.0f, 0.90f, "%.2f");
	if (auto _tt = Util::HoverTooltipWrapper()) {
		ImGui::Text("%s", T(TKEY("scene_proxy_temporal_weight_tooltip"), "Blends the scene point-light 3D proxy with reprojected previous-frame irradiance (0 disables temporal smoothing)."));
	}
	{
		const char* proxyDebugLabels[] = {
			"Off",
			"Proxy Irradiance Only",
			"Routing Path Colors",
			"Temporal Reprojection"
		};
		int proxyDbg = static_cast<int>(std::min(lightProxyDebugMode, 3u));
		if (ImGui::Combo(T(TKEY("light_proxy_debug_view"), "Light Proxy Debug View"), &proxyDbg, proxyDebugLabels, 4)) {
			lightProxyDebugMode = static_cast<uint32_t>(std::clamp(proxyDbg, 0, 3));
		}
		if (auto _tt = Util::HoverTooltipWrapper()) {
			ImGui::Text("%s", T(TKEY("light_proxy_debug_view_tooltip"),
				"Session-only visualization for sprite/Cross/Ribbon point lighting.\n"
				"- Proxy Irradiance Only: shows direct local proxy + VS Seg C without sun/ambient/emissive/T5 bounce.\n"
				"- Routing Path Colors: Green=LocalAtlas, Yellow=SceneProxy+VS Seg C, Magenta=Scene+ParticleProxy, Blue=SceneProxy only, Gray=Unlit.\n"
				"- Temporal Reprojection: Red=history blend weight, Green=reactive diff, Blue=fresh/unreprojected, Cyan=SceneProxy inactive."));
		}
	}
	{
		uint32_t sceneLightEmitterCount = 0;
		for (const auto& emitter : emitters) {
			if (emitter.sceneLight.emitLight && emitter.quota > 0)
				++sceneLightEmitterCount;
		}
		const bool llfLoaded = globals::features::lightLimitFix.loaded;
		ImGui::Text(T(TKEY("scene_lighting_status"), "Particle scene lighting: emitters=%u; cap=%u; LightLimitFix=%s"),
			sceneLightEmitterCount, settings.MaxParticleSceneLights, llfLoaded ? "Ready" : "Not loaded");
		ImGui::Text(T(TKEY("light_proxy_status"), "Light proxy: scene=%s (temporal=%s, w=%.2f) | particle=%s | localAtlas=%u"),
			lightProxy.lastSceneValid ? "on" : "off",
			lightProxy.lastSceneTemporalUsed ? "on" : "off",
			settings.SceneProxyTemporalWeight,
			lightProxy.lastParticleValid ? "on" : "off",
			lightProxy.lastLocalAtlasSlots);
	}
	ImGui::Checkbox(T(TKEY("screen_space_bounce"), "Screen-Space Bounce"), &settings.EnableScreenSpaceBounce);
	if (auto _tt = Util::HoverTooltipWrapper()) {
		ImGui::Text("%s", T(TKEY("screen_space_bounce_tooltip"), "Samples Screen Space GI diffuse bounce at particle/volume centers across Billboard, Ribbon, Transparent Mesh, and Froxel Volume (requires SSGI)."));
	}
	if (ImGui::Checkbox(T(TKEY("transparent_motion_vectors"), "Transparent Motion Vectors"), &settings.TransparentMotionVectors)) {
		renderPS = nullptr;
		renderPSProbe = nullptr;
		shaderCompilationAttempted = false;
		volumeRenderer.ClearShaders();
		ribbonConsumer.pixel[0] = nullptr;
		ribbonConsumer.attempted = false;
	}
	if (auto _tt = Util::HoverTooltipWrapper()) {
		ImGui::Text("%s", T(TKEY("transparent_motion_vectors_tooltip"), "Writes coverage-weighted screen-space motion vectors for transparent particles into native kMOTION_VECTOR (skipped in VR or when diagnostics are active)."));
	}

	ImGui::Checkbox(T(TKEY("use_texture_color"), "Use Texture Colour"), &settings.UseTextureColor);
	if (ImGui::IsItemHovered())
		ImGui::SetTooltip(T(TKEY("use_texture_color_tooltip"),
			"Where the particle's colour comes from.\n\n"
			"Off (the default): the emitter's colour key is the only colour in the material - the sprite's own RGB is dropped. The emitter's colour is its [Appearance] Color0..3 curve, scaled by the particle's own colour, so every particle of an emitter shares the emitter's colour ramp.\n\n"
			"On: the sprite's own RGB is the only colour in the material - the emitter's colour is dropped and the sprite is drawn in the colour the DDS carries.\n\n"
			"Either way the sprite's alpha is the coverage and the emitter's alpha still applies: it is the lifetime and the fade, not the colour. An emitter without a sprite (no Texture in its INI) always uses the emitter's colour, because the procedural fallback has no colour of its own."));

	{
		const char* skyVisibilityState = lastLightingFrame.skyVisibility.available
			? T(TKEY("lighting_available"), "available")
			: T(TKEY("lighting_input_unavailable"), "unavailable at last consumption");
		const char* shadowState = lastLightingFrame.directionalShadow.available
			? T(TKEY("lighting_available"), "available")
			: T(TKEY("lighting_input_unavailable"), "unavailable at last consumption");
		const std::string lightingState = I18n::GetSingleton()->Format(
			TKEY("lighting_state"),
			{ { "skylighting", skyVisibilityState }, { "shadow", shadowState } },
			"Scene lighting - sky visibility: {skylighting} | directional shadow: {shadow}");
		ImGui::TextWrapped("%s", lightingState.c_str());
		if (ImGui::IsItemHovered())
			ImGui::SetTooltip(T(TKEY("lighting_state_tooltip"),
				"The scene's real lighting, which the particles receive when their emitter asks for it.\n\n"
				"Every emitter decides for itself how much of it it takes: the [Appearance] Lit key of the emitter's INI, from 0 (the default - the sprite is self lit) to 1 (the scene's lighting is the only thing that decides the colour).\n\n"
				"The terms are the ones Community Shaders gives its own opaque surfaces: the ambient light of the sky, reduced by the sky's visibility at the particle's own position (the Skylighting feature), the directional light and its shadow. A term whose feature is not loaded is left out, and the rest of the lighting is unaffected.\n\n"
				"An emitter can also give out light of its own: the [Appearance] Emissive key, from 0 (the default - the particle does not glow) to 1 (as bright as its own colour) and beyond, which is an HDR glow for embers and fire. It is added to what the scene lights, so it is independent of Lit."));
	}

	ImGui::SeparatorText(T(TKEY("section_depth_sorting"), "Depth & Sorting"));

	ImGui::Checkbox("Depth Occlusion", &settings.DepthOcclusion);
	if (ImGui::IsItemHovered())
		ImGui::SetTooltip("Let scene geometry hide particles. The draw tests every pixel against the main depth buffer, so a wall, an actor or the ground in front of a particle hides exactly the pixels it covers. Emitters can override this one by one with [Emitter] DepthTest = On / Off.");

	ImGui::Checkbox("Depth Sort", &settings.DepthSort);
	if (ImGui::IsItemHovered())
		ImGui::SetTooltip("Sort each emitter's particles back to front before drawing them.\n\nThe alpha and premultiplied blend modes need it: they blend with the sprite's own alpha. Additive emitters are not sorted either way.");

	ImGui::SeparatorText(T(TKEY("section_placement"), "Placement & Emitters"));

	if (ImGui::Checkbox("Follow Player", &settings.FollowPlayer))
		GPUParticlesNativeInputs::Inputs::Get().Invalidate();
	if (ImGui::IsItemHovered())
		ImGui::SetTooltip("Move the emission origin with the player.\n\nThis is a GLOBAL switch: every emitter that is not attached to a node is spawned from the same player position and the same offset. An emitter attached to a node ignores it.");

	const auto drawOffsetInput = [](const char* label, float& offset) {
		const float previous = offset;
		if (ImGui::InputFloat(label, &offset, 0.0f, 0.0f, "%.3f"))
			offset = std::isfinite(offset) ? std::clamp(offset, -500000.0f, 500000.0f) : previous;
		if (ImGui::IsItemHovered())
			ImGui::SetTooltip(T(TKEY("offset_tooltip"), "World space offset added to the emission origin (the player while Follow Player is on, otherwise the INI Shape/Position).\n\nType a number directly. Range: -500000 to 500000 world units."));
	};
	drawOffsetInput(T(TKEY("offset_x"), "Offset X"), settings.FollowOffsetX);
	drawOffsetInput(T(TKEY("offset_y"), "Offset Y"), settings.FollowOffsetY);
	drawOffsetInput(T(TKEY("offset_z"), "Offset Z"), settings.FollowOffsetZ);

	ImGui::Separator();

	ImGui::Text("Emitters loaded: %d", static_cast<int>(emitters.size()));
	if (emitters.empty())
		ImGui::TextWrapped("No emitter INI was found under Data\\SKSE\\Plugins\\GPUParticles\\Emitters.");

	for (size_t emitterIndex = 0; emitterIndex < emitters.size(); emitterIndex++) {
		const auto& emitter = emitters[emitterIndex];
		const uint32_t quota = emitter.quota;
		const bool starved = quota == 0;

		ImGui::BulletText("%s  [%s]", emitter.name.c_str(), emitter.fileName.c_str());

		ImGui::SameLine();
		if (starved) {
			ImGui::TextColored(ImVec4(1.0f, 0.35f, 0.35f, 1.0f), "0 / %u slots - STARVED", emitter.maxParticles);
		} else if (quota < emitter.maxParticles) {
			ImGui::TextColored(ImVec4(1.0f, 0.75f, 0.30f, 1.0f), "%u / %u slots - truncated", quota, emitter.maxParticles);
		} else {
			ImGui::Text("%u slots", quota);
		}
		if (ImGui::IsItemHovered())
			ImGui::SetTooltip("Slots granted / slots requested. The pool is handed out first come, first served in file name order.");

		ImGui::SameLine();
		ImGui::Text("| alive %u", emitter.lastAliveCount);
		if (ImGui::IsItemHovered())
			ImGui::SetTooltip("Live particles in this emitter's pool range, read back from its freelist while this panel is open.");

		ImGui::SameLine();
		ImGui::Text("| spawned %u", emitter.lastSpawnCount);
		if (ImGui::IsItemHovered())
			ImGui::SetTooltip("Particles this emitter spawned on the last simulated frame.");

		ImGui::SameLine();
		ImGui::Text("| burst %u x %.2fs x %d", emitter.burstCount, emitter.burstInterval, emitter.burstCycles);
		if (ImGui::IsItemHovered())
			ImGui::SetTooltip("Count = particles per burst (0 turns bursts off), Interval = seconds between automatic bursts, Cycles = automatic burst count (-1 unlimited, 0 manual only).");

		ImGui::SameLine();
		const char* depthLabel = emitter.depthTest == DepthTest::On   ? "on" :
		                         emitter.depthTest == DepthTest::Off ? "off" :
		                                                               (settings.DepthOcclusion ? "on (inherit)" : "off (inherit)");
		ImGui::Text("| depth: %s", depthLabel);
		if (ImGui::IsItemHovered())
			ImGui::SetTooltip("Whether scene geometry hides this emitter, from [Emitter] DepthTest. Inherit follows Depth Occlusion (%s).", settings.DepthOcclusion ? "on" : "off");

		ImGui::SameLine();
		if (emitter.attachNode) {
			ImGui::TextColored(ImVec4(0.45f, 0.85f, 0.45f, 1.0f), "| node: %s", emitter.attachLabel.c_str());
			if (ImGui::IsItemHovered())
				ImGui::SetTooltip("This emitter's spawn origin follows this engine node's world position every frame.");
		} else if (!emitter.attachLabel.empty()) {
			ImGui::TextColored(ImVec4(1.0f, 0.75f, 0.30f, 1.0f), "| node: unresolved");
			if (ImGui::IsItemHovered())
				ImGui::SetTooltip("%s", emitter.attachLabel.c_str());
		} else {
			ImGui::TextDisabled("| node: -");
		}

		if (emitter.litAmount > 0.0f || emitter.sceneLight.emitLight) {
			static constexpr const char* kCacheModeNames[] = { "Auto", "FrustumProxy", "VertexDirect", "LocalAtlas" };
			const char* cacheName = kCacheModeNames[std::min(emitter.sceneLight.lightCacheMode, 3u)];
			const uint32_t atlasSlot = emitterIndex < instanceLocalAtlasSlotPlusOne.size() ? instanceLocalAtlasSlotPlusOne[emitterIndex] : 0u;
			ImGui::SameLine();
			if (atlasSlot > 0u) {
				ImGui::Text("| emitCh:0x%02X recv:0x%02X %s(slot=%u)",
					emitter.sceneLight.emitLightChannel, emitter.sceneLight.receiveLightMask, cacheName, atlasSlot - 1u);
			} else {
				ImGui::Text("| emitCh:0x%02X recv:0x%02X %s",
					emitter.sceneLight.emitLightChannel, emitter.sceneLight.receiveLightMask, cacheName);
			}
		}

		ImGui::SameLine();
		ImGui::PushID(static_cast<int>(emitterIndex));
		ImGui::BeginDisabled(emitter.burstCount == 0 || starved);
		if (ImGui::Button("Trigger"))
			TriggerBurstByIndex(emitterIndex);
		ImGui::EndDisabled();
		if (ImGui::IsItemHovered())
			ImGui::SetTooltip("Fire one burst of %u particles from this emitter on the next frame.", emitter.burstCount);
		ImGui::PopID();
	}

	if (ImGui::Button("Trigger All Burst Sources"))
		TriggerAllBursts();
	if (ImGui::IsItemHovered())
		ImGui::SetTooltip("Fire one burst from every loaded emitter on the next frame.");
	ImGui::SameLine();
	if (ImGui::Button(T(TKEY("reload_emitters"), "Reload Emitters")))
		LoadEmitters(true);
	if (ImGui::IsItemHovered())
		ImGui::SetTooltip("%s", T(TKEY("reload_emitters_tooltip"), "Re-read Data\\SKSE\\Plugins\\GPUParticles\\Emitters and reload their textures, meshes, and point clouds. Clears existing particles without restarting the game."));

	const uint32_t configuredCapacity = GetParticleCapacity();
	ImGui::SeparatorText("Particle Counts");
	ImGui::Text("Pool slots: %u (allocated %u of %u)", lastActiveParticles, bufferCapacity, configuredCapacity);

	uint64_t totalRequested = 0;
	uint64_t totalGranted = 0;
	uint64_t totalAlive = 0;
	for (const auto& emitter : emitters) {
		totalRequested += emitter.maxParticles;
		totalGranted += emitter.quota;
		totalAlive += emitter.lastAliveCount;
	}
	ImGui::Text("Requested %llu / granted %llu / alive %llu",
		static_cast<unsigned long long>(totalRequested),
		static_cast<unsigned long long>(totalGranted),
		static_cast<unsigned long long>(totalAlive));
	if (totalRequested > configuredCapacity)
		ImGui::TextColored(ImVec4(1.0f, 0.35f, 0.35f, 1.0f), "The INI set asks for more slots than the pool has: raise Particle Capacity, or lower MaxParticles.");
	else if (bufferCapacity == 0 && totalRequested > 0)
		ImGui::TextDisabled("The particle pool has not been built yet - it is built on the first frame the particles are drawn.");

	ImGui::SeparatorText("Node Attachment");
	ImGui::TextWrapped("Attach an emitter's spawn origin (or Scene Mesh emission target) to a live engine node.");

	if (emitters.empty()) {
		ImGui::TextUnformatted("No emitters loaded, nothing to attach.");
	} else {
		attachTargetEmitter = std::clamp(attachTargetEmitter, 0, static_cast<int>(emitters.size()) - 1);

		{
			std::vector<std::string> emitterLabels;
			std::vector<const char*> emitterLabelPointers;
			emitterLabels.reserve(emitters.size());
			emitterLabelPointers.reserve(emitters.size());
			for (size_t i = 0; i < emitters.size(); i++) {
				emitterLabels.push_back(std::to_string(i) + ": " + emitters[i].name + " [" + emitters[i].fileName + "]");
			}
			for (const auto& label : emitterLabels) {
				emitterLabelPointers.push_back(label.c_str());
			}
			ImGui::Combo("Emitter", &attachTargetEmitter, emitterLabelPointers.data(), static_cast<int>(emitterLabelPointers.size()));
			if (ImGui::IsItemHovered())
				ImGui::SetTooltip("Which loaded emitter the Attach and Detach buttons act on.");
		}

		if (ImGui::Combo("Node source", &scanSource, "Player (3D)\0Crosshair target\0Console selected\0Camera (world root)\0")) {
			ScanNodesForGui(scanSource);
		}
		scanSource = std::clamp(scanSource, 0, static_cast<int>(NodeSource::Count) - 1);
		if (ImGui::IsItemHovered())
			ImGui::SetTooltip("Where the node list is read from (Player, Crosshair target, Console selected reference, or World Root Camera).");

		ImGui::Combo("Anchor", &attachAnchor, "Node pivot (world.translate)\0Bounds centre (worldBound.center)\0");
		attachAnchor = std::clamp(attachAnchor, 0, static_cast<int>(AttachAnchor::Count) - 1);
		if (ImGui::IsItemHovered())
			ImGui::SetTooltip("Which point of the attached node the emission origin follows.");

		if (ImGui::Button("Scan nodes")) {
			ScanNodesForGui(scanSource);
		}
		ImGui::SameLine();
		if (ImGui::Button("Scan player")) {
			scanSource = static_cast<int>(NodeSource::Player);
			ScanNodesForGui(scanSource);
		}
		ImGui::SameLine();
		ImGui::TextUnformatted(scanStatus.c_str());

		ImGui::BeginChild("##GPUParticlesNodePicker", ImVec2(0.0f, 220.0f), ImGuiChildFlags_Borders);
		for (int i = 0; i < static_cast<int>(scannedNodes.size()); i++) {
			const auto& node = scannedNodes[i];
			const auto* attachedNode = emitters[attachTargetEmitter].attachNode.get();
			const bool attachedHere = attachedNode && scannedRoot &&
			                          FollowNodePath(scannedRoot.get(), node.path) == attachedNode;
			ImGui::PushID(i);
			if (ImGui::Selectable(node.label.c_str(), scanSelection == i)) {
				scanSelection = i;
			}
			ImGui::PopID();
			if (attachedHere) {
				ImGui::SameLine();
				ImGui::TextColored(ImVec4(0.45f, 0.85f, 0.45f, 1.0f), "<- attached");
			}
		}
		ImGui::EndChild();

		ImGui::Checkbox("Rotate direction with node", &attachRotateDirection);
		if (ImGui::IsItemHovered())
			ImGui::SetTooltip("Apply the node's world rotation to the emitter's Direction and Gravity.");

		ImGui::BeginDisabled(scanSelection < 0 || scanSelection >= static_cast<int>(scannedNodes.size()));
		if (ImGui::Button("Attach selected emitter to selected node")) {
			AttachSelectedEmitter();
		}
		ImGui::EndDisabled();
		if (ImGui::IsItemHovered())
			ImGui::SetTooltip("Bind this emitter's spawn origin to the selected engine node.");

		const auto& selectedEmitter = emitters[attachTargetEmitter];
		ImGui::SameLine();
		ImGui::BeginDisabled(selectedEmitter.attachNode == nullptr && selectedEmitter.attachLabel.empty());
		if (ImGui::Button("Detach")) {
			DetachSelectedEmitter();
		}
		ImGui::EndDisabled();
		if (ImGui::IsItemHovered())
			ImGui::SetTooltip("Remove this emitter's attachment and fall back to the INI Position / FollowPlayer source.");

		if (shadowAnchorDiagnostics.enabled) {
			ImGui::SameLine();
			ImGui::BeginDisabled(selectedEmitter.attachNode == nullptr);
			if (ImGui::Button(T(TKEY("shadow_anchor_bind_node"), "Bind anchor to this node"))) {
				BindShadowAnchorToEmitterNode();
			}
			ImGui::EndDisabled();
			if (ImGui::IsItemHovered())
				ImGui::SetTooltip(T(TKEY("shadow_anchor_bind_node_tooltip"),
					"Make the fixed world anchor follow this emitter's node."));
		}

		const float3 resolvedOrigin = ResolveWorldOrigin(selectedEmitter);
		ImGui::Text("Origin: (%.2f, %.2f, %.2f)", resolvedOrigin.x, resolvedOrigin.y, resolvedOrigin.z);
		if (selectedEmitter.attachNode) {
			ImGui::SameLine();
			ImGui::TextColored(ImVec4(0.45f, 0.85f, 0.45f, 1.0f), "| attached: %s", selectedEmitter.attachLabel.c_str());
		} else if (!selectedEmitter.attachLabel.empty()) {
			ImGui::SameLine();
			ImGui::TextColored(ImVec4(1.0f, 0.75f, 0.30f, 1.0f), "| %s", selectedEmitter.attachLabel.c_str());
		} else {
			ImGui::SameLine();
			ImGui::TextDisabled("| not attached");
		}
		if (selectedEmitter.shape.type == ShapeType::Mesh) {
			if (selectedEmitter.shape.meshSource == MeshShapeSource::Scene) {
				const auto status = meshSceneCapture.DescribeEmitterStatus(static_cast<uint32_t>(attachTargetEmitter));
				ImGui::Text("Mesh emission (Scene): %s", status.c_str());
			} else {
				const auto* surf = static_cast<size_t>(attachTargetEmitter) < meshEmissionSurfaces.size()
					? meshEmissionSurfaces[static_cast<size_t>(attachTargetEmitter)].get()
					: nullptr;
				if (surf && surf->hasCachedArea)
					ImGui::Text("Mesh emission (File): Ready (%u tris, area=%.0f)", surf->triangleCount, surf->cachedTotalArea);
				else
					ImGui::Text("Mesh emission (File): %s (%u tris)", surf ? "Ready" : "Unavailable", surf ? surf->triangleCount : 0u);
			}
			if (selectedEmitter.shape.meshNormalSmooth > 0.0f) {
				ImGui::TextDisabled("  INI NormalSmooth = %.2f, NormalSmoothRadius = %.1f%s",
					selectedEmitter.shape.meshNormalSmooth, selectedEmitter.shape.meshNormalSmoothRadius,
					selectedEmitter.spawnRateArea > 0.0f ? ", SpawnRateArea active" : "");
			} else {
				ImGui::TextDisabled("  INI NormalSmooth = 0.0 (flat face normals)%s",
					selectedEmitter.spawnRateArea > 0.0f ? ", SpawnRateArea active" : "");
			}
		}

		ImGui::Separator();
		ImGui::Text("Attached emitters: %zu of %zu", static_cast<size_t>(std::count_if(emitters.begin(), emitters.end(),
																							  [](const EmitterDefinition& a_definition) { return a_definition.attachNode != nullptr; })),
			emitters.size());
		for (size_t index = 0; index < emitters.size(); index++) {
			const auto& emitter = emitters[index];
			if (!emitter.attachNode && emitter.attachLabel.empty()) {
				continue;
			}
			ImGui::BulletText("%s  [%s]  %s", emitter.name.c_str(), emitter.fileName.c_str(),
				emitter.attachNode ? emitter.attachLabel.c_str() : "unresolved");
		}

		ImGui::BeginDisabled(settings.Attachments.empty());
		if (ImGui::Button("Clear all attachments")) {
			logger::info("[GPU Particles] Clearing {} attachment spec(s) from the table", settings.Attachments.size());
			settings.Attachments.clear();
			ApplyAttachments();
		}
		ImGui::EndDisabled();
		if (ImGui::IsItemHovered())
			ImGui::SetTooltip("Remove every attachment for every emitter.");

		ImGui::TextDisabled("Attachments are stored with settings and re-resolved on Reload Emitters or restart.");
	}

	if (ImGui::CollapsingHeader(T(TKEY("section_debug_diagnostics"), "Debug & Diagnostics"))) {
		// Expensive diagnostic readbacks run only while this developer section is expanded.
		diagnosticsPanelVisible = true;

		ImGui::Checkbox(T(TKEY("show_debug_overlay"), "Show Debug Overlay"), &showDebugOverlay);
		if (auto _tt = Util::HoverTooltipWrapper()) {
			ImGui::Text("%s", T(TKEY("show_debug_overlay_tooltip"), "Draws node/GPU projection crosshairs and top-left coordinate telemetry on screen when an emitter is attached."));
		}
		{
			auto bounceDebugGuard = Util::DisableGuard(!settings.EnableScreenSpaceBounce);
			ImGui::Checkbox(T(TKEY("debug_visualize_bounce"), "Debug: Isolate Bounce Light"), &settings.DebugVisualizeBounce);
		}
		ImGui::Checkbox(T(TKEY("debug_visualize_motion_vectors"), "Debug: Visualize Motion Vectors"), &settings.DebugVisualizeMotionVectors);

		ImGui::Combo("Depth Function", &settings.DepthFuncMode, "Less Equal (derived)\0Greater Equal (probe)\0");
		settings.DepthFuncMode = std::clamp(settings.DepthFuncMode, 0, 1);
		if (ImGui::IsItemHovered())
			ImGui::SetTooltip("TEMPORARY probe: the comparison the occlusion depth state uses.");

		ImGui::Combo("Soft Particle UV", &settings.SoftParticleUVPath, "positionCS (derived)\0viewToUV (probe)\0");
		settings.SoftParticleUVPath = std::clamp(settings.SoftParticleUVPath, 0, 1);
		if (ImGui::IsItemHovered())
			ImGui::SetTooltip("TEMPORARY probe: which screen position the soft particle fade samples scene depth with.");

		const uint32_t lastUpdateFrame = frameLifecycle.Frame();
		const uint32_t updateAge = globals::state ? globals::state->frameCount - lastUpdateFrame : 0;
		const bool lastUpdateValid = frameLifecycle.IsReady(lastUpdateFrame, false);
		const char* updateSource = frameLifecycle.Source() == GPUParticlesFrame::Phase::Early ?
		                              T(TKEY("frame_update_early"), "Early") : T(TKEY("frame_update_late"), "Late fallback");
		const char* updateResult = !lastUpdateValid ? T(TKEY("frame_update_invalidated"), "Invalidated / unavailable") :
		                          frameLifecycle.Advanced() ? T(TKEY("frame_update_advanced"), "Advanced") : T(TKEY("frame_update_frozen"), "Frozen");
		ImGui::Text(T(TKEY("frame_update_status"), "Last CPU update: frame=%u; age=%u; generation=%llu (current=%llu); source=%s; %s"),
			lastUpdateFrame, updateAge, static_cast<unsigned long long>(frameLifecycle.PublishedGeneration()),
			static_cast<unsigned long long>(frameLifecycle.Generation()), updateSource, updateResult);
		ImGui::TextWrapped(T(TKEY("frame_update_boundary"), "Last CPU submission of particle pool/timing only; not current consumer readiness, GPU completion or material/atlas readiness."));

		if (ImGui::TreeNode(T(TKEY("lighting_consumption"), "Last consumed lighting inputs"))) {
			const auto show = [](const char* name, const ParticleLighting::TermState& term) {
				ImGui::Text(T(TKEY("lighting_term_state"), "%s: available=%u; frame=%u; epoch=%llu; reason=%s"),
					name, static_cast<unsigned>(term.available), term.frame, static_cast<unsigned long long>(term.epoch), term.reason);
			};
			show(T(TKEY("lighting_core"), "Shared context"), lastLightingFrame.core);
			show(T(TKEY("lighting_ambient"), "SH ambient"), lastLightingFrame.ambient);
			show(T(TKEY("lighting_ibl"), "Diffuse IBL"), lastLightingFrame.ibl);
			show(T(TKEY("lighting_sky"), "Sky visibility"), lastLightingFrame.skyVisibility);
			show(T(TKEY("lighting_directional"), "Directional light"), lastLightingFrame.directional);
			show(T(TKEY("lighting_directional_shadow"), "Directional shadow"), lastLightingFrame.directionalShadow);
			show(T(TKEY("lighting_point"), "Point lighting"), lastLightingFrame.point);
			show(T(TKEY("lighting_local_shadow"), "Local shadows"), lastLightingFrame.localShadow);
			ImGui::TreePop();
		}

		const auto& pointSnapshot = globals::features::lightLimitFix.particleSnapshot;
		ImGui::Text(T(TKEY("point_lighting_statistics"), "Point lights: %u; shadow records: %u; room boxes: %u; unsupported rooms: %u"),
			pointSnapshot.publication.count, pointLighting.shadowCount,
			static_cast<uint32_t>(pointSnapshot.rooms.size()), pointSnapshot.unsupportedRooms);

		auto& writeTrace = ParticleShadowDiagnostics::writeTrace;
		ImGui::BeginDisabled(writeTrace.status == ParticleShadowDiagnostics::WriteStatus::Armed || writeTrace.status == ParticleShadowDiagnostics::WriteStatus::Collecting);
		if (ImGui::Button(T(TKEY("point_shadow_write_capture"), "Capture next local-shadow write frame"))) writeTrace.Arm();
		ImGui::EndDisabled();
		ImGui::Text(T(TKEY("point_shadow_write_summary"), "Write trace: status=%u (0 idle / 1 armed / 2 collecting / 3 complete); frame=%u; events=%u/64; truncated=%u"),
			static_cast<unsigned>(writeTrace.status), writeTrace.frame, writeTrace.count, static_cast<unsigned>(writeTrace.truncated));
		ImGui::TextWrapped(T(TKEY("point_shadow_write_help"), "One full main-shadow frame, CPU metadata only. Automatically completes at the next main-shadow entry."));
		if (ImGui::TreeNode(T(TKEY("point_shadow_write_events"), "Local-shadow write events"))) {
			static constexpr const char* kindNames[] = { "RenderEntry", "Draw", "RenderExit", "EarlyPrepass", "Consume" };
			for (uint32_t index = 0; index < writeTrace.count; ++index) {
				const auto& event = writeTrace.events[index];
				ImGui::Separator();
				ImGui::Text(T(TKEY("point_shadow_write_event"), "[%u] %s light=%p draws=%u descriptors=%u flags=%u maps=%u"),
					index, kindNames[static_cast<unsigned>(event.kind)], reinterpret_cast<void*>(event.light.identity), event.draws,
					event.light.descriptorCount, event.light.lightTypeFlags, event.light.shadowMapCount);
				for (uint32_t part = 0; part < 2 && part < event.light.descriptorCount; ++part) {
					const auto& descriptor = event.light.descriptors[part];
					ImGui::Text(T(TKEY("point_shadow_descriptor"), "Descriptor[%u]: target=%u index=%u enabled=%u port=(%d,%d,%d,%d)"),
						part, descriptor.target, descriptor.slice, descriptor.enabled, descriptor.port[0], descriptor.port[1], descriptor.port[2], descriptor.port[3]);
				}
				if (event.kind != ParticleShadowDiagnostics::WriteKind::Draw) continue;
				const auto& depth = event.depth; const auto& texture = event.texture;
				ImGui::Text(T(TKEY("point_shadow_write_depth"), "DSV=%p resource=%p dimension=%u format=%u array=%u first=%u count=%u mip=%u"),
					reinterpret_cast<void*>(event.depthView), reinterpret_cast<void*>(event.resource), depth.dimension, depth.format,
					static_cast<unsigned>(depth.arrayView), depth.firstSlice, depth.sliceCount, depth.mip);
				ImGui::Text(T(TKEY("point_shadow_write_texture"), "Texture2D=%u size=%ux%u slices=%u format=%u mips=%u samples=%u; viewports=%u"),
					static_cast<unsigned>(texture.texturePresent), texture.width, texture.height, texture.textureSlices,
					texture.textureFormat, texture.textureMipLevels, texture.sampleCount, event.viewportCount);
				for (uint32_t port = 0; port < event.viewportCount && port < event.viewports.size(); ++port) {
					const auto& viewport = event.viewports[port];
					ImGui::Text(T(TKEY("point_shadow_write_viewport"), "Viewport[%u]: xy=(%g,%g) size=(%g,%g) depth=(%g,%g)"),
						port, viewport.TopLeftX, viewport.TopLeftY, viewport.Width, viewport.Height, viewport.MinDepth, viewport.MaxDepth);
				}
			}
			ImGui::TreePop();
		}

		ImGui::Text(T(TKEY("point_shadow_private_snapshot"), "Private shadow snapshot: epoch=%llu; frozen records=%u; storage=%.1f MiB"),
			static_cast<unsigned long long>(ParticleShadowRuntime::Epoch()), ParticleShadowRuntime::FrozenCount(),
			static_cast<double>(ParticleShadowRuntime::SnapshotBytes()) / (1024.0 * 1024.0));
		const auto snapshotDiagnostic = ParticleShadowRuntime::GetDiagnostics();
		const auto& completedProduction = snapshotDiagnostic.production;
		const auto& completedConsume = snapshotDiagnostic.consume;
		ImGui::TextWrapped(T(TKEY("point_shadow_pipeline_summary"), "Snapshot pipeline: begin=%s; freeze=%s; consume=%s; hooks=0x%04X/0x1FFF"),
			snapshotDiagnostic.begin.reason, completedProduction.reason, completedConsume.reason, snapshotDiagnostic.hookMask);
		if (ImGui::TreeNode(T(TKEY("point_shadow_pipeline_details"), "Snapshot pipeline diagnostics"))) {
			ImGui::TextWrapped(T(TKEY("point_shadow_pipeline_frames"), "Latest Begin: frame=%u epoch=%llu result=%s; completed production: frame=%u epoch=%llu begin=%s freeze=%s"),
				snapshotDiagnostic.begin.frame, static_cast<unsigned long long>(snapshotDiagnostic.begin.epoch), snapshotDiagnostic.begin.reason,
				completedProduction.frame, static_cast<unsigned long long>(completedProduction.epoch), completedProduction.beginReason, completedProduction.reason);
			ImGui::TextWrapped(T(TKEY("point_shadow_pipeline_invalidation"), "First production invalidation=%s; foreign observations=%u; nested producers=%u"),
				completedProduction.invalidation, completedProduction.foreign, completedProduction.nesting);
			ImGui::TextWrapped(T(TKEY("point_shadow_pipeline_observations"), "Candidates=%u; observed draws=%u; target draws=%u; depth clears=%u; target clears=%u; source writes=%u; unknown command lists=%u"),
				completedProduction.candidates, completedProduction.draws, completedProduction.targetDraws,
				completedProduction.clears, completedProduction.targetClears, completedProduction.writes, completedProduction.unknownCommands);
			ImGui::TextWrapped(T(TKEY("point_shadow_pipeline_proofs"), "Missing proofs=%u; invalid proofs=%u; final frozen records=%u; atlas result=%s HRESULT=0x%08X"),
				completedProduction.proofMissing, completedProduction.proofInvalid, completedProduction.frozen,
				completedProduction.atlasReason, static_cast<unsigned>(completedProduction.atlasResult));
			const auto& texture = completedProduction.texture;
			const auto& view = completedProduction.view;
			ImGui::TextWrapped(T(TKEY("point_shadow_pipeline_texture"), "Source texture: size=%ux%u slices=%u format=%u mips=%u samples=%u quality=%u usage=%u bind=0x%X cpu=0x%X misc=0x%X"),
				texture.Width, texture.Height, texture.ArraySize, static_cast<unsigned>(texture.Format), texture.MipLevels,
				texture.SampleDesc.Count, texture.SampleDesc.Quality, static_cast<unsigned>(texture.Usage),
				texture.BindFlags, texture.CPUAccessFlags, texture.MiscFlags);
			ImGui::Text(T(TKEY("point_shadow_pipeline_view"), "Source SRV: dimension=%u format=%u"),
				static_cast<unsigned>(view.ViewDimension), static_cast<unsigned>(view.Format));
			if (view.ViewDimension == D3D11_SRV_DIMENSION_TEXTURE2DARRAY) {
				ImGui::Text(T(TKEY("point_shadow_pipeline_view_range"), "Source SRV array: first=%u count=%u mip=%u mip levels=%u"),
					view.Texture2DArray.FirstArraySlice, view.Texture2DArray.ArraySize, view.Texture2DArray.MostDetailedMip, view.Texture2DArray.MipLevels);
			}
			const auto& makeShadow = completedProduction.makeShadow;
			for (size_t index = 1; index < makeShadow.reasons.size(); ++index) {
				if (makeShadow.reasons[index]) {
					ImGui::Text(T(TKEY("point_shadow_pipeline_make_reason"), "Frozen MakeShadow %s: rejected=%u"),
						ParticleShadowDiagnostics::Name(static_cast<ParticleShadowDiagnostics::Reason>(index)), makeShadow.reasons[index]);
				}
			}
			if (makeShadow.first.present) {
				const auto& sample = makeShadow.first;
				ImGui::TextWrapped(T(TKEY("point_shadow_pipeline_make_first"), "First frozen rejection: reason=%s light=%p descriptors=%u maps=%u failed part=%u radius=%g bias=%g"),
					ParticleShadowDiagnostics::Name(sample.reason), reinterpret_cast<void*>(sample.identity),
					sample.descriptorCount, sample.shadowMapCount, sample.failedPart, sample.radius, sample.bias);
				for (uint32_t part = 0; part < sample.descriptorCount && part < sample.descriptors.size(); ++part) {
					const auto& descriptor = sample.descriptors[part];
					ImGui::Text(T(TKEY("point_shadow_descriptor"), "Descriptor[%u]: target=%u index=%u enabled=%u port=(%d,%d,%d,%d)"),
						part, descriptor.target, descriptor.slice, descriptor.enabled, descriptor.port[0], descriptor.port[1], descriptor.port[2], descriptor.port[3]);
				}
			}
			ImGui::TextWrapped(T(TKEY("point_shadow_pipeline_consume"), "Completed consume: frame=%u epoch=%llu publication epoch=%llu result=%s candidates=%u accepted=%u"),
				completedConsume.frame, static_cast<unsigned long long>(completedConsume.epoch),
				static_cast<unsigned long long>(completedConsume.publicationEpoch), completedConsume.reason, completedConsume.candidates, completedConsume.accepted);
			ImGui::TreePop();
		}

		const auto& shadowDiagnostic = globals::features::lightLimitFix.particleShadowDiagnostics;
		const auto& shadowCapture = shadowDiagnostic.capture;
		const auto& shadowConsume = shadowDiagnostic.consume;
		const char* runtime = REL::Module::IsVR() ? "VR" : (REL::Module::IsAE() ? "AE" : "SE");
		ImGui::Text(T(TKEY("point_shadow_summary"), "Local shadow diagnostics (%s): capture frame=%u called=%u; consume frame=%u called=%u; current=%u"),
			runtime, shadowCapture.frame, static_cast<unsigned>(shadowCapture.called), shadowConsume.frame,
			static_cast<unsigned>(shadowConsume.called), globals::state->frameCount);
		ImGui::Text(T(TKEY("point_shadow_counts"), "Active shadow entries=%u; legacy descriptor captures=%u; duplicate-invalidated=%u; consumer shadow lights=%u; accepted frozen=%u"),
			shadowCapture.candidates, shadowCapture.captured, shadowCapture.duplicateInvalidations, shadowConsume.candidates, shadowConsume.accepted);
		if (ImGui::TreeNode(T(TKEY("point_shadow_details"), "Local shadow diagnostic details"))) {
			ImGui::Text(T(TKEY("point_shadow_calls"), "Calls (total capture/consume)=%llu/%llu; latest-frame capture/consume calls=%u/%u"),
				static_cast<unsigned long long>(shadowDiagnostic.earlyCalls), static_cast<unsigned long long>(shadowDiagnostic.consumeCalls),
				shadowCapture.callsInFrame, shadowConsume.callsInFrame);
			for (size_t index = 1; index < shadowCapture.reasons.size(); ++index) {
				if (shadowCapture.reasons[index] || shadowConsume.reasons[index])
					ImGui::Text(T(TKEY("point_shadow_reason"), "%s: capture=%u consume=%u"),
						ParticleShadowDiagnostics::Name(static_cast<ParticleShadowDiagnostics::Reason>(index)), shadowCapture.reasons[index], shadowConsume.reasons[index]);
			}
			auto drawSample = [&](const ParticleShadowDiagnostics::Sample& sample) {
				if (!sample.present) return;
				const auto& view = sample.view;
				ImGui::Text(T(TKEY("point_shadow_view"), "View: present=%u dimension=%u format=%u mip=%u levels=%u; array=%u first=%u count=%u"),
					static_cast<unsigned>(view.present), view.dimension, view.format, view.mip, view.viewMipLevels,
					static_cast<unsigned>(view.arrayView), view.firstSlice, view.sliceCount);
				if (!view.arrayView)
					ImGui::TextUnformatted(T(TKEY("point_shadow_nonarray"), "Array fields unavailable: SRV is not Texture2DArray."));
				ImGui::Text(T(TKEY("point_shadow_texture"), "Texture: resource=%u Texture2D=%u width=%u height=%u arraySize=%u format=%u mips=%u samples=%u"),
					static_cast<unsigned>(view.resourcePresent), static_cast<unsigned>(view.texturePresent), view.width, view.height,
					view.textureSlices, view.textureFormat, view.textureMipLevels, view.sampleCount);
				if (!sample.lightPresent) {
					ImGui::TextUnformatted(T(TKEY("point_shadow_no_light"), "No light descriptor in this failure sample."));
					return;
				}
				ImGui::Text(T(TKEY("point_shadow_light"), "Light=%p; flags D/P/F=%u/%u/%u; mapCount=%u; descriptors=%u; failedPart=%u; radius=%g; bias=%g"),
					reinterpret_cast<void*>(sample.identity), sample.lightTypeFlags & 1u, (sample.lightTypeFlags >> 1) & 1u, (sample.lightTypeFlags >> 2) & 1u,
					sample.shadowMapCount, sample.descriptorCount, sample.failedPart, sample.radius, sample.bias);
				for (size_t index = 0; index < sample.descriptors.size() && index < sample.descriptorCount; ++index) {
					const auto& descriptor = sample.descriptors[index];
					ImGui::Text(T(TKEY("point_shadow_descriptor"), "Descriptor[%u]: target=%u index=%u enabled=%u port=(%d,%d,%d,%d)"),
						static_cast<unsigned>(index), descriptor.target, descriptor.slice, descriptor.enabled,
						descriptor.port[0], descriptor.port[1], descriptor.port[2], descriptor.port[3]);
				}
			};
			const char* noFailure = T(TKEY("point_shadow_no_failure"), "none (this invocation)");
			ImGui::Text(T(TKEY("point_shadow_capture_sample"), "Capture first failure: %s"), shadowCapture.first.present ? ParticleShadowDiagnostics::Name(shadowCapture.first.reason) : noFailure);
			drawSample(shadowCapture.first);
			ImGui::Text(T(TKEY("point_shadow_consume_sample"), "Consume first failure: %s"), shadowConsume.first.present ? ParticleShadowDiagnostics::Name(shadowConsume.first.reason) : noFailure);
			drawSample(shadowConsume.first);
			ImGui::TreePop();
		}

		DrawTransmittanceDiagnostics();

		ImGui::SeparatorText("Debug Readouts & Probes");

		if (!settings.Enabled)
			ImGui::TextColored(ImVec4(1.0f, 0.75f, 0.30f, 1.0f), "Disabled: the readout below is from the last frame that drew.");
		const int readoutIndex = emitters.empty() ? -1 : std::clamp(attachTargetEmitter, 0, static_cast<int>(emitters.size()) - 1);
		const float3 worldSource = readoutIndex < 0 ? float3(0.0f, 0.0f, 0.0f) : ResolveWorldOrigin(emitters[readoutIndex]);
		const float3 sourceToCamera = worldSource - lastCameraPos;
		const bool readoutAttached = readoutIndex >= 0 && emitters[readoutIndex].attachNode != nullptr;
		const std::string readoutLabel = readoutIndex < 0 ? std::string() :
													  emitters[readoutIndex].name + " [" + emitters[readoutIndex].fileName + "]";
		ImGui::Text("World source%s: (%.2f, %.2f, %.2f)%s%s",
			readoutLabel.empty() ? "" : (" (" + readoutLabel + ")").c_str(),
			worldSource.x, worldSource.y, worldSource.z,
			readoutAttached ? "   [attached: engine node]" : "",
			(!readoutAttached && sourceOverride) ? "   [override: the probe position below]" : "");
		ImGui::Text("Camera pos:   (%.2f, %.2f, %.2f)   dEye = %.2f", lastCameraPos.x, lastCameraPos.y, lastCameraPos.z, sourceToCamera.Length());

		float2 sourceNdc{};
		const bool haveSourceNdc = lastPerFrameValid && ProjectToNdcUploaded(lastPerFrame, sourceToCamera, sourceNdc);
		if (haveSourceNdc)
			ImGui::Text("Source screen UV: (%.3f, %.3f)", sourceNdc.x * 0.5f + 0.5f, 0.5f - sourceNdc.y * 0.5f);
		else
			ImGui::TextUnformatted("Source screen UV: n/a");

		for (size_t emitterIndex = 0; emitterIndex < emitters.size(); ++emitterIndex) {
			const auto& emitter = emitters[emitterIndex];
			if (!emitter.probeParticleValid) {
				ImGui::Text("  [%u] %s: particle n/a (%u/%u alive in window)", static_cast<uint32_t>(emitterIndex), emitter.fileName.c_str(),
					emitter.probeAliveInWindow, std::min(emitter.quota, kProbeSlots));
				continue;
			}
			const float3 particleToCamera = emitter.probeParticlePosition - lastCameraPos;
			float2 particleNdc{};
			const bool haveParticleNdc = lastPerFrameValid && ProjectToNdcUploaded(lastPerFrame, particleToCamera, particleNdc);
			if (haveParticleNdc)
				ImGui::Text("  [%u] %s: particle (%.2f, %.2f, %.2f) dEye = %.2f  UV (%.3f, %.3f)", static_cast<uint32_t>(emitterIndex), emitter.fileName.c_str(),
					emitter.probeParticlePosition.x, emitter.probeParticlePosition.y, emitter.probeParticlePosition.z,
					particleToCamera.Length(), particleNdc.x * 0.5f + 0.5f, 0.5f - particleNdc.y * 0.5f);
			else
				ImGui::Text("  [%u] %s: particle (%.2f, %.2f, %.2f) dEye = %.2f  UV n/a", static_cast<uint32_t>(emitterIndex), emitter.fileName.c_str(),
					emitter.probeParticlePosition.x, emitter.probeParticlePosition.y, emitter.probeParticlePosition.z,
					particleToCamera.Length());
		}

		ImGui::SeparatorText("Projection Probe / Emission Source Override");
		ImGui::Combo("Mode", &settings.ProjectionProbe, "Off (shipping)\0Absolute world position\0Camera relative offset\0No camera subtract\0Camera minus world\0No View rotation\0View twice\0Inverse view first\0No billboard (dots)\0World axis billboard\0Emitter centre\0Transpose lateral rows (probe)\0");
		settings.ProjectionProbe = std::clamp(settings.ProjectionProbe, 0, static_cast<int>(DebugProjectionMode::TransposeLateral));

		ImGui::Combo("Camera Origin", &settings.CameraOriginProbe, "Eye (shadow state, shipping)\0FrameBuffer::CameraPosAdjust (cached)\0WorldRootCamera translation\0");
		settings.CameraOriginProbe = std::clamp(settings.CameraOriginProbe, 0, static_cast<int>(CameraOriginSource::CameraObject));

		ImGui::Combo("Matrix Source", &settings.MatrixSourceProbe, "Engine pair (cameraView * cameraProj)\0Engine view-projection (one matrix, what the terrain uses)\0");
		settings.MatrixSourceProbe = std::clamp(settings.MatrixSourceProbe, 0, static_cast<int>(MatrixSource::TerrainViewProj));

		const bool hadSourceOverride = sourceOverride;
		ImGui::Checkbox("Override Emission Source", &sourceOverride);

		ImGui::DragFloat("Inject X", &settings.InjectX, 1.0f, -1.0e7f, 1.0e7f, "%.1f");
		ImGui::DragFloat("Inject Y", &settings.InjectY, 1.0f, -1.0e7f, 1.0e7f, "%.1f");
		ImGui::DragFloat("Inject Z", &settings.InjectZ, 1.0f, -1.0e7f, 1.0e7f, "%.1f");

		if (ImGui::Button("= Camera")) {
			settings.InjectX = lastCameraPos.x;
			settings.InjectY = lastCameraPos.y;
			settings.InjectZ = lastCameraPos.z;
			sourceOverride = true;
		}
		ImGui::SameLine();
		if (ImGui::Button("= Player")) {
			if (auto* player = RE::PlayerCharacter::GetSingleton()) {
				const auto position = player->GetPosition();
				settings.InjectX = position.x;
				settings.InjectY = position.y;
				settings.InjectZ = position.z;
				sourceOverride = true;
			}
		}
		ImGui::SameLine();
		const int probeIndex = emitters.empty() ? -1 : std::clamp(attachTargetEmitter, 0, static_cast<int>(emitters.size()) - 1);
		ImGui::BeginDisabled(probeIndex < 0 || !emitters[probeIndex].probeParticleValid);
		if (ImGui::Button("= Particle")) {
			settings.InjectX = emitters[probeIndex].probeParticlePosition.x;
			settings.InjectY = emitters[probeIndex].probeParticlePosition.y;
			settings.InjectZ = emitters[probeIndex].probeParticlePosition.z;
			sourceOverride = true;
		}
		ImGui::EndDisabled();
		ImGui::SameLine();
		if (ImGui::Button("= INI (clear)"))
			sourceOverride = false;
		if (hadSourceOverride != sourceOverride)
			GPUParticlesNativeInputs::Inputs::Get().Invalidate();

		ImGui::Checkbox("Debug: tint particles magenta", &settings.DebugTintMagenta);
		ImGui::Checkbox("Clip Probe (GPU position readout)", &clipProbeRequested);
		ImGui::Checkbox("Measure On Screen (1 frame in 30)", &screenMeasureRequested);

	if (ImGui::CollapsingHeader(T(TKEY("volume_visibility_tests"), "Volume visibility tests"))) {
		bool changed = ImGui::Checkbox(T(TKEY("volume_test_sprite_depth"), "Bypass sprite depth compatibility gate"), &volumeVisibilityTests.bypassSpriteDepth);
		ImGui::TextWrapped(T(TKEY("volume_test_sprite_depth_help"), "On mismatch, skip ALL sprites and detach the incompatible DSV; continue only if volume requests exist. This does not disable global depth testing."));
		changed |= ImGui::Checkbox(T(TKEY("volume_test_camera"), "Relax volume camera gate"), &volumeVisibilityTests.relaxCamera);
		ImGui::TextWrapped(T(TKEY("volume_test_camera_help"), "Use the already resolved camera or Draw's existing previous-camera fallback. Only the volume mirror/current-resolve requirement is relaxed; valid viewport and finite, nonsingular inverse remain mandatory. No identity camera is invented."));
		changed |= ImGui::Checkbox(T(TKEY("volume_test_scene_depth"), "Disable volume scene-depth clipping"), &volumeVisibilityTests.disableSceneDepth);
		ImGui::TextWrapped(T(TKEY("volume_test_scene_depth_help"), "Volume requests only: ignore scene-depth clipping and missing scene depth. Sprite depth, INI settings and fog are unchanged. All three tests are session-only and default OFF; combine them as needed."));
		if (changed) volumeVisibilityAttempt = {};
		const auto& attempt = volumeVisibilityAttempt;
		if (!attempt.valid) {
			ImGui::TextUnformatted(T(TKEY("volume_test_waiting"), "Waiting for a new Draw attempt."));
		} else {
			ImGui::Text(T(TKEY("volume_test_attempt"), "Last CPU Draw attempt: frame=%u, age=%u frames (not a pixel visibility test)"), attempt.frame,
				globals::state ? globals::state->frameCount - attempt.frame : 0u);
			ImGui::TextUnformatted(T(TKEY("volume_test_tristate"), "State values: -1 = not reached, 0 = no/failed, 1 = yes/passed."));
			ImGui::Text(T(TKEY("volume_test_depth_status"), "Sprite depth mismatch=%d; volume requests=%u"), attempt.spriteMismatch, attempt.requests);
			ImGui::Text(T(TKEY("volume_test_camera_status"), "Camera mirror=%d; resolved this attempt=%d; previous-camera fallback=%d"), attempt.mirror, attempt.resolved, attempt.previousCamera ? 1 : 0);
			ImGui::Text(T(TKEY("volume_test_gate_status"), "Volume outer camera/viewport/input gate=%d; inverse finite/nonsingular=%d"), attempt.cameraGate, attempt.inverseFinite);
			const char* result = T(TKEY("volume_test_not_reached"), "Not reached (inspect gates above)");
			switch (attempt.result) {
			case GPUParticlesVolume::DrawResult::MissingInputs: result = T(TKEY("volume_test_missing_inputs"), "Missing renderer inputs/shaders"); break;
			case GPUParticlesVolume::DrawResult::NoAcceptedAssets: result = T(TKEY("volume_test_no_assets"), "No accepted assets/requests"); break;
			case GPUParticlesVolume::DrawResult::UploadFailed: result = T(TKEY("volume_test_upload_failed"), "Upload/draw preparation failed"); break;
			case GPUParticlesVolume::DrawResult::Submitted: result = T(TKEY("volume_test_submitted"), "Draw submitted by CPU (does NOT prove visible pixels)"); break;
			default: break;
			}
			ImGui::Text(T(TKEY("volume_test_renderer_status"), "Renderer: %s"), result);
		}
	}

	// The material diagnostics. Session only: they are not in the settings file, so a
	// diagnostic left switched on cannot leak into the next session. They change what the
	// pixel shader does with the sprite - nothing else: the blend state, the sort and the
	// draw itself are untouched.
	//
	// The section starts closed, because a diagnostic that is left on is a diagnostic that
	// is still changing the picture.
	if (ImGui::CollapsingHeader(T(TKEY("material_diagnostics"), "Material diagnostics"))) {
		// The material stage diagnostics. They measure the shipping path's OWN stages,
		// one stage at a time, and they are the group that answers "which stage changed
		// the number".
		//
		// They come first because the switches below CHANGE the material: a switch left
		// on would change the thing being measured. The two groups are therefore
		// mutually exclusive - while a stage diagnostic is running the switches below
		// are disabled, and the shader ignores them as well.
		const bool stageDiagnosticRunning =
			materialDiagnostics.stageDiagnosticMode != static_cast<int>(MaterialStageDiagnosticMode::Off);

		const char* stageModeItems[] = {
			T(TKEY("stage_diag_mode_off"), "Off (the shipping path)"),
			T(TKEY("stage_diag_mode_straight"), "The stage's own colour"),
			T(TKEY("stage_diag_mode_local"), "The stage's own error"),
			T(TKEY("stage_diag_mode_cumulative"), "The whole chain's error"),
		};
		const int stageModeBefore = materialDiagnostics.stageDiagnosticMode;
		ImGui::Combo(T(TKEY("stage_diag_mode"), "Stage diagnostic"), &materialDiagnostics.stageDiagnosticMode, stageModeItems, IM_ARRAYSIZE(stageModeItems));
		materialDiagnostics.stageDiagnosticMode = std::clamp(materialDiagnostics.stageDiagnosticMode, 0, static_cast<int>(MaterialStageDiagnosticMode::CumulativeError));
		// The shadow diagnostic and the stage diagnostic are mutually exclusive: only
		// one diagnostic may change the picture at a time, so a screenshot says which
		// one produced it. Only an EXPLICIT change turns the other one off - merely
		// opening this section must not silence a diagnostic the user set up.
		if (materialDiagnostics.stageDiagnosticMode != stageModeBefore &&
			materialDiagnostics.stageDiagnosticMode != static_cast<int>(MaterialStageDiagnosticMode::Off))
			shadowDiagnostics.mode = static_cast<int>(ShadowDiagnosticMode::Off);
		if (ImGui::IsItemHovered())
			ImGui::SetTooltip(T(TKEY("stage_diag_mode_tooltip"),
				"The stage diagnostic starts from resolved material colour and coverage, AFTER texture/emitter source selection. It does not inspect raw DDS pixels or verify that source selection was correct.\n\n"
				"Lighting and emission are disabled during this diagnostic. The same material composition and coverage/fade path is measured; the switches below are ignored.\n\n"
				"'The stage's own colour' recovers the selected stage's straight colour and draws it opaque. 'The stage's own error' checks that stage's arithmetic; 'The whole chain's error' also catches errors made earlier after the resolved input.\n\n"
				"The resolved input has no independent stage expectation. Error verdicts therefore start after material composition, not at source selection."));

		// The stage.
		//
		// The stage list comes from ONE rule: a stage the mode does not offer is one
		// that NormalizeStageDiagnosticStage would move, so the list and the stored
		// value cannot disagree. The sample is only in the straight colour view - it is
		// the source of the chain, so there is nothing to compare it against - and the
		// fade stage is not in the stage-local error, because its value is a
		// reconstruction and the comparison there would compare it with itself.
		const char* stageItems[4];
		int stageValues[4];
		int stageCount = 0;
		for (int stage = 0; stage <= static_cast<int>(MaterialStage::Fog); ++stage) {
			if (NormalizeStageDiagnosticStage(materialDiagnostics.stageDiagnosticMode, stage) != stage)
				continue;
			const char* stageLabel = stage == static_cast<int>(MaterialStage::Sample)
				? T(TKEY("stage_diag_stage_sample"), "Resolved material input")
				: stage == static_cast<int>(MaterialStage::Tint)
					? T(TKEY("stage_diag_stage_tint"), "After material composition")
					: stage == static_cast<int>(MaterialStage::Fade)
						? T(TKEY("stage_diag_stage_fade"), "After the soft and near fade")
						: T(TKEY("stage_diag_stage_fog"), "After the fog");
			stageItems[stageCount] = stageLabel;
			stageValues[stageCount] = stage;
			++stageCount;
		}
		// The stored stage follows the same rule, so switching to an error mode while
		// the sample is selected moves it to the colour key.
		materialDiagnostics.stageDiagnosticStage = NormalizeStageDiagnosticStage(
			materialDiagnostics.stageDiagnosticMode, materialDiagnostics.stageDiagnosticStage);

		// The stage value is kept in the struct; the combo works on the index into the
		// item list, and the two are not the same when a stage is left out.
		int stageIndex = 0;
		for (int i = 0; i < stageCount; ++i) {
			if (stageValues[i] == materialDiagnostics.stageDiagnosticStage)
				stageIndex = i;
		}
		if (ImGui::Combo(T(TKEY("stage_diag_stage"), "Stage"), &stageIndex, stageItems, stageCount))
			materialDiagnostics.stageDiagnosticStage = stageValues[stageIndex];
		if (ImGui::IsItemHovered())
			ImGui::SetTooltip(T(TKEY("stage_diag_stage_tooltip"),
				"'Resolved material input' is the selected material colour and opacity, not the sprite as fetched. With UseTextureColor off it shows the authored emitter RGB curve or BaseColor fallback; it is not raw DDS RGB. Source selection itself is outside this stage oracle.\n\n"
				"'After material composition' is the actual common compose result, with lighting and emission disabled for the diagnostic. 'After the fog' is the actual final diagnostic material.\n\n"
				"'After the soft and near fade' is reconstructed from the compose result and soft/near factor because production accumulates all fades together. It is not offered as a stage-local error.\n\n"
				"The resolved input is available as a straight-colour view only: comparing it with itself would prove nothing. Error verdicts start after composition. Coverage fades scale RGB and alpha together."));

		const char* stageInputItems[] = {
			T(TKEY("stage_diag_input_real"), "Resolved material colour"),
			T(TKEY("stage_diag_input_fixed"), "A fixed colour"),
		};
		ImGui::Combo(T(TKEY("stage_diag_input"), "Input"), &materialDiagnostics.stageDiagnosticInput, stageInputItems, IM_ARRAYSIZE(stageInputItems));
		materialDiagnostics.stageDiagnosticInput = std::clamp(materialDiagnostics.stageDiagnosticInput, 0, static_cast<int>(MaterialStageInput::Fixed));
		if (ImGui::IsItemHovered())
			ImGui::SetTooltip(T(TKEY("stage_diag_input_tooltip"),
				"'Resolved material colour' uses the selected BaseColor input after emitter/texture selection. It does not mean raw texture RGB.\n\n"
				"'A fixed colour' replaces that resolved colour while keeping resolved input coverage. Both choices disable lighting and emission and test only common composition and fades; neither verifies the source-selection rules."));

		ImGui::BeginDisabled(materialDiagnostics.stageDiagnosticInput != static_cast<int>(MaterialStageInput::Fixed));
		const char* stageFixedItems[] = {
			T(TKEY("stage_diag_fixed_white"), "White"),
			T(TKEY("stage_diag_fixed_red"), "Red"),
			T(TKEY("stage_diag_fixed_green"), "Green"),
			T(TKEY("stage_diag_fixed_blue"), "Blue"),
		};
		ImGui::Combo(T(TKEY("stage_diag_fixed"), "Fixed colour"), &materialDiagnostics.stageDiagnosticFixedRGB, stageFixedItems, IM_ARRAYSIZE(stageFixedItems));
		materialDiagnostics.stageDiagnosticFixedRGB = std::clamp(materialDiagnostics.stageDiagnosticFixedRGB, 0, 3);
		ImGui::EndDisabled();
		if (ImGui::IsItemHovered())
			ImGui::SetTooltip(T(TKEY("stage_diag_fixed_tooltip"),
				"The fixed linear colour replaces resolved material RGB and retains resolved input coverage. The common composition still applies life alpha once. Lighting and emission are disabled in this diagnostic."));

		// The legend: what the three verdict colours mean, and what the verdict is NOT.
		ImGui::TextColored(ImVec4(0.0f, 1.0f, 0.0f, 1.0f), "%s", T(TKEY("stage_diag_legend_ok"), "green: the stage agrees with its expectation"));
		ImGui::TextColored(ImVec4(1.0f, 0.0f, 0.0f, 1.0f), "%s", T(TKEY("stage_diag_legend_bad"), "red: the stage does not agree, or a value is not finite"));
		ImGui::TextColored(ImVec4(0.0f, 0.0f, 1.0f, 1.0f), "%s", T(TKEY("stage_diag_legend_no_coverage"), "blue: the expected coverage is (near) zero, so there is no colour to judge"));
		ImGui::TextWrapped("%s", T(TKEY("stage_diag_legend_blend"),
			"The verdict is drawn opaque, with the emitter's OWN blend mode: under Alpha it covers the background where it is drawn, under Additive it is added to it. It is a measurement of the material stages, not the final picture.\n\n"
			"It does NOT verify input/source selection, raw DDS contents, lighting or emission, the correctness of fade/depth/fog factors, blending, overlapping particles or post processing. The stage oracle starts only at resolved material input."));

		// What the stage diagnostic is currently looking at, in one line, so a screenshot
		// of the panel says what was selected when it was taken.
		if (stageDiagnosticRunning) {
			const char* stageName = materialDiagnostics.stageDiagnosticStage == static_cast<int>(MaterialStage::Tint)
				? T(TKEY("stage_diag_stage_tint_short"), "after composition")
				: materialDiagnostics.stageDiagnosticStage == static_cast<int>(MaterialStage::Fade)
					? T(TKEY("stage_diag_stage_fade_short"), "after the fade")
					: materialDiagnostics.stageDiagnosticStage == static_cast<int>(MaterialStage::Fog)
						? T(TKEY("stage_diag_stage_fog_short"), "after the fog")
						: T(TKEY("stage_diag_stage_sample_short"), "resolved input");
			const char* modeName = materialDiagnostics.stageDiagnosticMode == static_cast<int>(MaterialStageDiagnosticMode::StraightColour)
				? T(TKEY("stage_diag_mode_straight_short"), "own colour")
				: materialDiagnostics.stageDiagnosticMode == static_cast<int>(MaterialStageDiagnosticMode::LocalError)
					? T(TKEY("stage_diag_mode_local_short"), "stage error")
					: T(TKEY("stage_diag_mode_cumulative_short"), "chain error");
			const std::string stateText = I18n::GetSingleton()->Format(
				TKEY("stage_diag_state"),
				{ { "mode", modeName }, { "stage", stageName } },
				"Stage diagnostic: {mode} | {stage}");
			ImGui::TextColored(ImVec4(0.35f, 0.85f, 1.0f, 1.0f), "%s", stateText.c_str());
		}

		// Views show resolved material input after source selection, before lighting,
		// emission, life alpha and observation fades. They are not raw DDS inspection.
		//
		// They are disabled while a stage diagnostic is running: the two groups are
		// mutually exclusive, and a legacy switch left on must not be able to change
		// the baseline the stage diagnostic measures. The shadow diagnostic disables
		// them for the same reason: it replaces the material entirely.
		ImGui::BeginDisabled(stageDiagnosticRunning || shadowDiagnostics.mode != static_cast<int>(ShadowDiagnosticMode::Off));

		// The items are a table of translated strings rather than one "\0" separated
		// literal: "\0" inside a C++ literal is an octal escape, so a list written that
		// way carries no separator at all and the combo shows a single entry.
		const char* viewItems[] = {
			T(TKEY("diagnostic_view_normal"), "Normal (the shipping path)"),
			T(TKEY("diagnostic_view_rgb"), "Resolved input RGB (before lighting)"),
			T(TKEY("diagnostic_view_alpha"), "Resolved input coverage (grey)"),
		};
		ImGui::Combo(T(TKEY("diagnostic_view"), "View"), &materialDiagnostics.view, viewItems, IM_ARRAYSIZE(viewItems));
		materialDiagnostics.view = std::clamp(materialDiagnostics.view, 0, static_cast<int>(MaterialView::SampledAlpha));
		if (ImGui::IsItemHovered())
			ImGui::SetTooltip(T(TKEY("diagnostic_view_tooltip"),
				"What the pixel shader draws instead of the material.\n\n"
				"A view is drawn with the emitter's OWN blend mode, like any other sprite: under Additive it is ADDED to the background and reads brighter than the numbers it shows, under Alpha it replaces the background wherever its alpha is one. Both views are drawn opaque, so the alpha is readable on its own.\n\n"
				"The views show resolved material RGB/coverage after source selection, before lighting, emission, life alpha and observation fades/fog. UseTextureColor off shows the authored emitter curve or BaseColor fallback, not raw DDS RGB. RGB is recovered from the diagnostic premultiplied reference; near-zero coverage has no recoverable colour. These views do not verify source selection."));

		// How many times the texture's alpha multiplies the sprite's COLOUR. The coverage
		// is not touched, so this axis isolates the darkening instead of changing the
		// shape of the sprite as well.
		const char* alphaCountItems[] = {
			T(TKEY("diagnostic_alpha_count_0"), "0 times (the colour is not multiplied by the alpha)"),
			T(TKEY("diagnostic_alpha_count_1"), "1 time (normal)"),
			T(TKEY("diagnostic_alpha_count_2"), "2 times (the colour is multiplied by the alpha again)"),
		};
		ImGui::Combo(T(TKEY("diagnostic_alpha_count"), "Texture alpha in the colour"), &materialDiagnostics.alphaCount, alphaCountItems, IM_ARRAYSIZE(alphaCountItems));
		materialDiagnostics.alphaCount = std::clamp(materialDiagnostics.alphaCount, 0, 2);
		if (ImGui::IsItemHovered())
			ImGui::SetTooltip(T(TKEY("diagnostic_alpha_count_tooltip"),
				"How many times the texture's alpha multiplies the sprite's COLOUR. The coverage is NOT touched, so this axis isolates the darkening instead of changing the shape of the sprite as well.\n\n"
				"1 time is the shipping path: the sprite arrives premultiplied, so its colour is already multiplied by the alpha once. 0 times undoes that multiply, and 2 times applies it again - which is what the old straight alpha path did, and what darkened a sprite's rim.\n\n"
				"Combine it with the 'Ignore DDS RGB' option below: that plus 2 times reproduces the double multiply exactly, on a sprite whose colour is known."));

		ImGui::Checkbox(T(TKEY("diagnostic_white_rgb"), "Ignore DDS RGB (use emitter colour only)"), &materialDiagnostics.whiteRGB);
		if (ImGui::IsItemHovered())
			ImGui::SetTooltip(T(TKEY("diagnostic_white_rgb_tooltip"),
				"The colour the DDS provides is DISCARDED; the sprite's coverage (its alpha) is kept exactly as it was sampled, so the shape of the sprite does not change. The emitter's colour key, the fade, the fog and the blend are the usual ones.\n\n"
				"Use it in the normal picture: Stage diagnostic Off, View Normal, the alpha count 1 time. Compare the same scene with and without it, then click 'Restore the material' - the switch is session only."));

		ImGui::Checkbox(T(TKEY("diagnostic_ignore_alpha"), "Ignore the texture's alpha"), &materialDiagnostics.ignoreAlpha);
		if (ImGui::IsItemHovered())
			ImGui::SetTooltip(T(TKEY("diagnostic_ignore_alpha_tooltip"),
				"The texture's alpha is ignored: the coverage becomes one and the colour becomes the sprite's own colour, recovered from the premultiplied sample.\n\n"
				"The recovery divides the premultiplied colour by the coverage, so it cannot bring back what that representation does not hold: where the coverage is at or below 0.0001 the division is skipped and the colour reads black. That is exactly the region the file leaves empty - a fully transparent pixel carries no colour in the premultiplied representation."));

		ImGui::Checkbox(T(TKEY("diagnostic_straight_output"), "Output the straight colour"), &materialDiagnostics.straightOutput);
		if (ImGui::IsItemHovered())
			ImGui::SetTooltip(T(TKEY("diagnostic_straight_output_tooltip"),
				"The output carries the straight colour instead of the premultiplied one, so the blend receives a colour that is not multiplied by the alpha. It is the comparison against the premultiplied path - the same sprite, the same coverage, one multiply different."));

		ImGui::Checkbox(T(TKEY("diagnostic_bypass_color_key"), "Bypass the colour key"), &materialDiagnostics.bypassColorKey);
		if (ImGui::IsItemHovered())
			ImGui::SetTooltip(T(TKEY("diagnostic_bypass_color_key_tooltip"),
				"The emitter's colour key curve is not applied: the sprite keeps its own colour. It takes one more suspicious factor out of the list - a dark rim that survives this is not the colour the emitter asks for."));

		ImGui::Checkbox(T(TKEY("diagnostic_bypass_fade"), "Bypass the soft and near fade"), &materialDiagnostics.bypassFade);
		if (ImGui::IsItemHovered())
			ImGui::SetTooltip(T(TKEY("diagnostic_bypass_fade_tooltip"),
				"Neither the soft particle fade nor the near fade is applied. A fade scales the sprite's coverage, so it can darken a sprite's edge - and the difference between this and the shipping path is what says whether the rim belongs to the fade."));

		ImGui::Checkbox(T(TKEY("diagnostic_bypass_fog"), "Bypass the fog"), &materialDiagnostics.bypassFog);
		if (ImGui::IsItemHovered())
			ImGui::SetTooltip(T(TKEY("diagnostic_bypass_fog_tooltip"),
				"The exponential height fog is not applied. The fog is a fade like any other, so it scales the coverage - and with it the sprite's edge."));

		// The legacy switches end here. They are ignored by the shader while a stage
		// diagnostic is running, exactly as they are disabled in the panel.
		ImGui::EndDisabled();

		// The state of the comparison in one line, so a screenshot of the panel says what
		// was switched on when it was taken.
		std::string switches;
		auto addSwitch = [&switches](const char* a_name) {
			if (!switches.empty())
				switches += ", ";
			switches += a_name;
		};
		if (materialDiagnostics.alphaCount == 0)
			addSwitch(T(TKEY("diagnostic_switch_alpha0"), "alpha 0x"));
		else if (materialDiagnostics.alphaCount == 2)
			addSwitch(T(TKEY("diagnostic_switch_alpha2"), "alpha 2x"));
		if (materialDiagnostics.ignoreAlpha)
			addSwitch(T(TKEY("diagnostic_switch_ignore_alpha"), "ignore alpha"));
		if (materialDiagnostics.whiteRGB)
			addSwitch(T(TKEY("diagnostic_switch_white"), "ignore DDS RGB"));
		if (materialDiagnostics.straightOutput)
			addSwitch(T(TKEY("diagnostic_switch_straight"), "straight output"));
		if (materialDiagnostics.bypassColorKey)
			addSwitch(T(TKEY("diagnostic_switch_no_color_key"), "no colour key"));
		if (materialDiagnostics.bypassFade)
			addSwitch(T(TKEY("diagnostic_switch_no_fade"), "no fade"));
		if (materialDiagnostics.bypassFog)
			addSwitch(T(TKEY("diagnostic_switch_no_fog"), "no fog"));

		const char* viewName = materialDiagnostics.view == static_cast<int>(MaterialView::SampledRGB)
			? T(TKEY("diagnostic_view_rgb_short"), "sampled RGB")
			: materialDiagnostics.view == static_cast<int>(MaterialView::SampledAlpha)
				? T(TKEY("diagnostic_view_alpha_short"), "sampled alpha")
				: T(TKEY("diagnostic_view_normal_short"), "normal");
		if (switches.empty() && materialDiagnostics.view == static_cast<int>(MaterialView::Normal)) {
			ImGui::Text("%s", T(TKEY("diagnostic_state_normal"), "Material: normal - the shipping path"));
		} else {
			const std::string stateText = I18n::GetSingleton()->Format(
				TKEY("diagnostic_state"),
				{ { "view", viewName }, { "switches", switches } },
				"Material: view {view} | {switches}");
			ImGui::TextColored(ImVec4(1.0f, 0.75f, 0.30f, 1.0f), "%s", stateText.c_str());
		}

		if (ImGui::Button(T(TKEY("diagnostic_restore"), "Restore the material")))
			materialDiagnostics = MaterialDiagnostics{};
		if (ImGui::IsItemHovered())
			ImGui::SetTooltip(T(TKEY("diagnostic_restore_tooltip"),
				"Put every switch above back to the shipping path: the material is drawn normally again. The switches are session only, so a restart does the same - but this is the one that does not cost a restart."));
	}

	// The shadow diagnostics. Session only, like the material diagnostics above, and
	// mutually exclusive with them: one diagnostic at a time, so a screenshot says
	// which one produced the picture.
	//
	// They answer a question the material diagnostics cannot: the scene's shadow is
	// gathered from the SCENE (the shadow map, the cascade splits, the camera's own
	// view projection), not out of the material, so no switch on the material can
	// change what it shows.
	if (ImGui::CollapsingHeader(T(TKEY("shadow_diagnostics"), "Shadow diagnostics"))) {
		const char* shadowModeItems[] = {
			T(TKEY("shadow_diag_mode_off"), "Off (the shipping path)"),
			T(TKEY("shadow_diag_mode_visibility"), "Shadow visibility (the shadow the production returned)"),
			T(TKEY("shadow_diag_mode_cascade"), "Cascade selection and range"),
			T(TKEY("shadow_diag_mode_coverage"), "Shadow coverage"),
			T(TKEY("shadow_diag_mode_rawvsm"), "Raw VSM (the map's own reading, no distance fade)"),
			T(TKEY("shadow_diag_mode_fade"), "Distance fade contribution"),
		};
		const int shadowModeBefore = shadowDiagnostics.mode;
		ImGui::Combo(T(TKEY("shadow_diag_mode"), "Shadow diagnostic"), &shadowDiagnostics.mode, shadowModeItems, IM_ARRAYSIZE(shadowModeItems));
		shadowDiagnostics.mode = std::clamp(shadowDiagnostics.mode, 0, static_cast<int>(ShadowDiagnosticMode::Fade));
		// Only an EXPLICIT change turns the material diagnostics off - merely opening
		// this section must not silence a diagnostic the user set up.
		if (shadowDiagnostics.mode != shadowModeBefore &&
			shadowDiagnostics.mode != static_cast<int>(ShadowDiagnosticMode::Off))
			materialDiagnostics.stageDiagnosticMode = static_cast<int>(MaterialStageDiagnosticMode::Off);
		if (ImGui::IsItemHovered())
			ImGui::SetTooltip(T(TKEY("shadow_diag_mode_tooltip"),
				"What the pixel shader draws instead of the material.\n\n"
				"'Shadow visibility' shows the shadow the PRODUCTION returned, as grey: black is fully occluded, white fully lit. It is the production's own number - the shader calls the production lighting gather and reads its shadow term, so this view cannot disagree with what the game lights the particle with.\n\n"
				"'Cascade selection and range' shows which of the two shadow cascades the production sampled, and whether the point is past the last one at all (where the production does not read the shadow map).\n\n"
				"'Shadow coverage' shows whether the shadow map's footprint reaches the particle's centre at all. It is judged on the RAW light space position: the production clamps that position before it samples the map, so a point outside the map reads the map's EDGE, and an edge reading is not a reading of this point.\n\n"
				"'Raw VSM' shows the shadow map's OWN reading of the point - the production's cascade selection, its mip and its cascade blend, but WITHOUT the distance fade. Black is fully occluded by the map, white fully lit by it.\n\n"
				"'Distance fade contribution' shows the other factor of the production's shadow: white (1) means the map's reading is used as it is, black (0) means the distance fade discarded it and the particle is fully lit. Red means the point is past the last cascade, where the production does not read the map at all and neither factor has a value.\n\n"
				"The production's shadow is the combination of the two: lerp(1, raw VSM, distance fade). Seeing both separately is what says WHICH of the two moved.\n\n"
				"The diagnostic draws the sprite's coverage and nothing else: the colour key, the lit amount, the emissive amount, the fog and the soft fade are all bypassed, so what is on screen is the shadow alone. The blend state and the depth test are the emitter's own.\n\n"
				"It does NOT change the production shadow and it does NOT say the production is wrong: it shows what the production read."));

		const bool shadowDiagnosticRunning = shadowDiagnostics.mode != static_cast<int>(ShadowDiagnosticMode::Off);

		// The legend: what the colours of the selected view mean.
		if (shadowDiagnosticRunning) {
			if (shadowDiagnostics.mode == static_cast<int>(ShadowDiagnosticMode::Visibility)) {
				ImGui::TextColored(ImVec4(0.85f, 0.85f, 0.85f, 1.0f), "%s", T(TKEY("shadow_diag_legend_visibility"),
					"grey: the shadow the production returned - black is fully occluded, white fully lit"));
			} else if (shadowDiagnostics.mode == static_cast<int>(ShadowDiagnosticMode::Cascade)) {
				ImGui::TextColored(ImVec4(0.0f, 1.0f, 0.0f, 1.0f), "%s", T(TKEY("shadow_diag_legend_cascade0"),
					"green: cascade 0 - the near cascade"));
				ImGui::TextColored(ImVec4(0.0f, 1.0f, 1.0f, 1.0f), "%s", T(TKEY("shadow_diag_legend_cascade1"),
					"cyan: cascade 1 - the far cascade"));
				ImGui::TextColored(ImVec4(1.0f, 1.0f, 0.0f, 1.0f), "%s", T(TKEY("shadow_diag_legend_blending"),
					"yellow: the two cascades are being blended"));
				ImGui::TextColored(ImVec4(1.0f, 0.0f, 0.0f, 1.0f), "%s", T(TKEY("shadow_diag_legend_beyond_range"),
					"red: past the last cascade - the shadow map is not read at all"));
			} else if (shadowDiagnostics.mode == static_cast<int>(ShadowDiagnosticMode::RawVSM)) {
				ImGui::TextColored(ImVec4(0.85f, 0.85f, 0.85f, 1.0f), "%s", T(TKEY("shadow_diag_legend_rawvsm"),
					"grey: the shadow map's own reading, with the production's cascade selection and blend but WITHOUT the distance fade - black is fully occluded by the map, white fully lit by it"));
				ImGui::TextColored(ImVec4(1.0f, 0.0f, 0.0f, 1.0f), "%s", T(TKEY("shadow_diag_legend_rawvsm_beyond"),
					"red: past the last cascade - the map is not read, so there is no raw reading to show"));
			} else if (shadowDiagnostics.mode == static_cast<int>(ShadowDiagnosticMode::Fade)) {
				ImGui::TextColored(ImVec4(0.85f, 0.85f, 0.85f, 1.0f), "%s", T(TKEY("shadow_diag_legend_fade"),
					"grey: the distance fade's contribution - white (1) means the map's reading is used as it is, black (0) means the fade discarded it and the particle is fully lit"));
				ImGui::TextColored(ImVec4(1.0f, 0.0f, 0.0f, 1.0f), "%s", T(TKEY("shadow_diag_legend_fade_beyond"),
					"red: past the last cascade - the map is not read, so the fade has nothing to fade"));
			} else {
				ImGui::TextColored(ImVec4(0.0f, 1.0f, 0.0f, 1.0f), "%s", T(TKEY("shadow_diag_legend_covered_both"),
					"green: inside both cascades' light space"));
				ImGui::TextColored(ImVec4(0.0f, 1.0f, 1.0f, 1.0f), "%s", T(TKEY("shadow_diag_legend_covered_cascade0"),
					"cyan: inside cascade 0's light space only"));
				ImGui::TextColored(ImVec4(1.0f, 1.0f, 0.0f, 1.0f), "%s", T(TKEY("shadow_diag_legend_covered_cascade1"),
					"yellow: inside cascade 1's light space only"));
				ImGui::TextColored(ImVec4(1.0f, 0.0f, 0.0f, 1.0f), "%s", T(TKEY("shadow_diag_legend_not_covered"),
					"red: inside neither - the map does not cover this point, and the production's clamp samples the map's edge instead"));
			}
			ImGui::TextColored(ImVec4(1.0f, 0.0f, 1.0f, 1.0f), "%s", T(TKEY("shadow_diag_legend_unavailable"),
				"magenta: the shadow is not available this frame - see the line below"));
		}

		// Whether the shadow can be read at all, and which of the three things it
		// needs is missing. The frame's own answer, not a guess made now.
		if (shadowDiagnosticRunning) {
			switch (lastFrameShadowAvailability) {
			case ShadowAvailability::Available:
				ImGui::TextColored(ImVec4(0.35f, 0.85f, 1.0f, 1.0f), "%s", T(TKEY("shadow_diag_available"),
					"the shadow map and the directional shadow data are there"));
				break;
			case ShadowAvailability::NoFeature:
				ImGui::TextColored(ImVec4(1.0f, 0.6f, 0.2f, 1.0f), "%s", T(TKEY("shadow_diag_unavailable_feature"),
					"unavailable: the Volumetric Shadows feature is not loaded, so the particle shader has no shadow map at all"));
				break;
			case ShadowAvailability::NoMap:
				ImGui::TextColored(ImVec4(1.0f, 0.6f, 0.2f, 1.0f), "%s", T(TKEY("shadow_diag_unavailable_map"),
					"unavailable: the Volumetric Shadows feature published no shadow map this frame"));
				break;
			case ShadowAvailability::NoLightData:
				ImGui::TextColored(ImVec4(1.0f, 0.6f, 0.2f, 1.0f), "%s", T(TKEY("shadow_diag_unavailable_light"),
					"unavailable: the directional shadow data (the cascade splits and the light space projections) is missing"));
				break;
			}
			ImGui::TextWrapped("%s", T(TKEY("shadow_diag_note"),
				"Magenta can also mean that the scene had no directional shadows this frame - the engine does not render a shadow map indoors or with the shadows switched off, and the production reads one in that case too.\n\n"
				"The view depth and the cascade selection are taken from the camera's own view projection, so they move when the camera turns even for a fixed world point. That is what the cascade view is for: it shows whether the camera's rotation moved the point into another cascade, past the last one, or into the distance fade."));
		}

		// The state of the diagnostic in one line, so a screenshot of the panel says
		// what was selected when it was taken.
		if (shadowDiagnosticRunning) {
			const char* modeName = shadowDiagnostics.mode == static_cast<int>(ShadowDiagnosticMode::Visibility)
				? T(TKEY("shadow_diag_mode_visibility_short"), "visibility")
				: shadowDiagnostics.mode == static_cast<int>(ShadowDiagnosticMode::Cascade)
					? T(TKEY("shadow_diag_mode_cascade_short"), "cascade")
					: shadowDiagnostics.mode == static_cast<int>(ShadowDiagnosticMode::RawVSM)
						? T(TKEY("shadow_diag_mode_rawvsm_short"), "raw VSM")
						: shadowDiagnostics.mode == static_cast<int>(ShadowDiagnosticMode::Fade)
							? T(TKEY("shadow_diag_mode_fade_short"), "distance fade")
							: T(TKEY("shadow_diag_mode_coverage_short"), "coverage");
			const std::string stateText = I18n::GetSingleton()->Format(
				TKEY("shadow_diag_state"),
				{ { "mode", modeName } },
				"Shadow diagnostic: {mode}");
			ImGui::TextColored(ImVec4(0.35f, 0.85f, 1.0f, 1.0f), "%s", stateText.c_str());
		}

		// The fixed world anchor. The shadow diagnostic above answers per particle,
		// and a particle MOVES: it is simulated, it is spawned and it dies. A number
		// that changes when the camera turns is therefore ambiguous - the point may
		// have changed with it. The anchor removes that ambiguity: it is one world
		// position, captured once, and the numbers below are the production's own
		// shadow terms AT THAT POSITION.
		//
		// The protocol is "capture, then rotate only": the anchor is the eye plus
		// the camera's forward direction times the distance below, so it stays put
		// while the camera turns. Moving the camera moves it, because the render
		// space is rebased around the player - which is why the numbers below are
		// only meaningful while the camera rotates.
		ImGui::SeparatorText(T(TKEY("shadow_anchor_title"), "Fixed world anchor"));
		ImGui::Checkbox(T(TKEY("shadow_anchor_enabled"), "Measure a fixed world point"), &shadowAnchorDiagnostics.enabled);
		if (ImGui::IsItemHovered())
			ImGui::SetTooltip(T(TKEY("shadow_anchor_enabled_tooltip"),
				"Measure the production's shadow terms at ONE fixed world point, instead of at a particle that moves.\n\n"
				"The probe is a pass of its own: one pixel, into a one pixel target, long after the sprites are drawn. The shipping particle draw never binds its UAV, so it keeps its early-Z rejection, and the numbers are read back asynchronously - the read back never waits for the GPU (docs/issues/performance.md).\n\n"
				"It runs a few times a second, not every frame: the point does not move, so the numbers only change when the camera turns."));
		ImGui::DragFloat(T(TKEY("shadow_anchor_distance"), "Distance in front of the eye"), &shadowAnchorDiagnostics.anchorDistance, 10.0f, 1.0f, 100000.0f, "%.0f");
		if (ImGui::IsItemHovered())
			ImGui::SetTooltip(T(TKEY("shadow_anchor_distance_tooltip"),
				"How far in front of the eye the capture puts the anchor. The anchor is a world point, so this decides how far from the camera the point being measured is - and the distance fade and the cascade selection both depend on it."));
		if (ImGui::Button(T(TKEY("shadow_anchor_capture"), "Capture anchor")))
			CaptureShadowAnchor();
		ImGui::SameLine();
		if (ImGui::Button(T(TKEY("shadow_anchor_clear"), "Clear")))
		{
			shadowAnchorDiagnostics.captured = false;
			shadowAnchorDiagnostics.haveValues = false;
			shadowAnchorDiagnostics.valuesFrame = 0;
			// The anchor is gone: a measurement of it must not be shown as a
			// measurement of whatever comes next.
			++shadowAnchorDiagnostics.revision;
			shadowAnchorDiagnostics.source = static_cast<int>(ShadowAnchorSource::None);
			shadowAnchorDiagnostics.emitterIndex = -1;
			shadowAnchorDiagnostics.following = false;
			shadowAnchorDiagnostics.nodeValid = false;
			shadowAnchorDiagnostics.sourceLabel.clear();
			shadowAnchorDiagnostics.emitterFile.clear();
		}
		if (ImGui::IsItemHovered())
			ImGui::SetTooltip(T(TKEY("shadow_anchor_clear_tooltip"),
				"Forget the anchor and its numbers. The next capture takes a new point."));

		// Where the anchor can be put WITHOUT guessing a distance in front of the
		// eye: at the centre of the cloud an emitter really spawns, or on the engine
		// node that emitter hangs under. The node binding is made in the Node
		// Attachment section above, next to the Attach button, because that is
		// where the node itself is picked.
		ImGui::Separator();
		ImGui::TextUnformatted(T(TKEY("shadow_anchor_placement"), "Where the anchor sits"));
		if (emitters.empty()) {
			ImGui::TextDisabled("%s", T(TKEY("shadow_anchor_no_emitters"), "No emitters loaded - there is nothing to place the anchor at"));
		} else {
			anchorEmitterIndex = std::clamp(anchorEmitterIndex, 0, static_cast<int>(emitters.size()) - 1);
			std::vector<std::string> emitterLabels;
			std::vector<const char*> emitterLabelPointers;
			emitterLabels.reserve(emitters.size());
			emitterLabelPointers.reserve(emitters.size());
			for (size_t i = 0; i < emitters.size(); i++) {
				emitterLabels.push_back(std::to_string(i) + ": " + emitters[i].name + " [" + emitters[i].fileName + "]");
			}
			for (const auto& label : emitterLabels) {
				emitterLabelPointers.push_back(label.c_str());
			}
			ImGui::Combo(T(TKEY("shadow_anchor_emitter"), "Anchor emitter"), &anchorEmitterIndex, emitterLabelPointers.data(), static_cast<int>(emitterLabelPointers.size()));
			if (ImGui::IsItemHovered())
				ImGui::SetTooltip(T(TKEY("shadow_anchor_emitter_tooltip"),
					"Which loaded emitter the 'Place at cloud centre' button acts on. This picker is the anchor's own: the Node Attachment section has a picker of its own, and that one names the emitter whose NODE the anchor can follow."));
			if (ImGui::Button(T(TKEY("shadow_anchor_place_emitter"), "Place at cloud centre"))) {
				PlaceShadowAnchorAtEmitterOrigin();
			}
			if (ImGui::IsItemHovered())
				ImGui::SetTooltip(T(TKEY("shadow_anchor_place_emitter_tooltip"),
					"Put the anchor at the point this emitter REALLY spawns from - the same resolved origin the draw uses this frame, so a node attachment, the source override and FollowPlayer are all already taken into account.\n\n"
					"It is a FIXED world point: the anchor stays where it was put, even if the emitter moves on afterwards. To measure a point that moves with a node, bind the anchor to that node instead."));
		}

		if (!shadowAnchorDiagnostics.captured) {
			ImGui::TextColored(ImVec4(1.0f, 0.6f, 0.2f, 1.0f), "%s", T(TKEY("shadow_anchor_not_captured"),
				"no anchor captured yet - press 'Capture anchor', then rotate the camera"));
		} else {
			// What put the anchor where it is. The numbers below are only
			// interpretable together with this: a point that follows a node
			// measures something different from a point that was placed once.
			const char* sourceKind = T(TKEY("shadow_anchor_source_none"), "unbound");
			switch (shadowAnchorDiagnostics.source) {
			case static_cast<int>(ShadowAnchorSource::EyeForward):
				sourceKind = T(TKEY("shadow_anchor_source_eye"), "eye forward");
				break;
			case static_cast<int>(ShadowAnchorSource::EmitterOrigin):
				sourceKind = T(TKEY("shadow_anchor_source_emitter"), "cloud centre");
				break;
			case static_cast<int>(ShadowAnchorSource::EmitterNode):
				sourceKind = T(TKEY("shadow_anchor_source_node"), "node");
				break;
			default:
				break;
			}
			ImGui::Text("%s: %s", T(TKEY("shadow_anchor_source"), "anchor source"), sourceKind);
			if (!shadowAnchorDiagnostics.sourceLabel.empty()) {
				ImGui::Text("  %s", shadowAnchorDiagnostics.sourceLabel.c_str());
			}

			// The follow state, and the three buttons that change it. A node that
			// cannot be resolved is stated here and never papered over: the anchor
			// keeps the position it had, so the numbers still describe the point
			// that is on screen.
			if (shadowAnchorDiagnostics.source == static_cast<int>(ShadowAnchorSource::EmitterNode)) {
				if (!shadowAnchorDiagnostics.nodeValid) {
					ImGui::TextColored(ImVec4(1.0f, 0.6f, 0.2f, 1.0f), "%s", T(TKEY("shadow_anchor_node_missing"),
						"the node is gone - the anchor stays where it was. It did not jump to the player and it did not jump to the origin"));
				} else if (shadowAnchorDiagnostics.following) {
					ImGui::TextColored(ImVec4(0.45f, 0.85f, 0.45f, 1.0f), "%s", T(TKEY("shadow_anchor_following"),
						"following the node - the anchor moves with it"));
				} else {
					ImGui::TextColored(ImVec4(1.0f, 0.75f, 0.30f, 1.0f), "%s", T(TKEY("shadow_anchor_frozen"),
						"frozen - the anchor keeps the position it had, so it can be measured while the camera only turns"));
				}

				ImGui::BeginDisabled(shadowAnchorDiagnostics.following);
				if (ImGui::Button(T(TKEY("shadow_anchor_freeze"), "Freeze"))) {
					FreezeShadowAnchor();
				}
				ImGui::EndDisabled();
				if (ImGui::IsItemHovered())
					ImGui::SetTooltip(T(TKEY("shadow_anchor_freeze_tooltip"),
						"Stop following the node and keep the position the anchor has right now. The binding is kept, so the follow can be resumed - and the point can be measured while the camera only turns."));
				ImGui::SameLine();
				ImGui::BeginDisabled(shadowAnchorDiagnostics.following || !shadowAnchorDiagnostics.nodeValid);
				if (ImGui::Button(T(TKEY("shadow_anchor_resume"), "Resume following"))) {
					ResumeShadowAnchorFollow();
				}
				ImGui::EndDisabled();
				if (ImGui::IsItemHovered())
					ImGui::SetTooltip(T(TKEY("shadow_anchor_resume_tooltip"),
						"Follow the node again. The anchor jumps back onto the node's current position, which is where it was when it was frozen."));
				ImGui::SameLine();
				if (ImGui::Button(T(TKEY("shadow_anchor_release"), "Release follow"))) {
					ReleaseShadowAnchorFollow();
				}
				if (ImGui::IsItemHovered())
					ImGui::SetTooltip(T(TKEY("shadow_anchor_release_tooltip"),
						"Drop the node binding. The anchor keeps the position it has and becomes an ordinary fixed world point - the numbers measured at it stay meaningful."));
			}

			// The captured point, in the render space the particles live in.
			ImGui::Text("%s", T(TKEY("shadow_anchor_world"), "anchor world position"));
			ImGui::Text("  (%.1f, %.1f, %.1f)",
				shadowAnchorDiagnostics.anchorWorld.x,
				shadowAnchorDiagnostics.anchorWorld.y,
				shadowAnchorDiagnostics.anchorWorld.z);

			DrawShadowAnchorReadout();
			if (!shadowAnchorDiagnostics.haveValues) {
				// Availability and every numeric label are shown by the readout above.
			} else {
				// The numbers, in the probe's own order (see ShadowAnchorProbe.hlsl).
				const float4& line0 = shadowAnchorDiagnostics.values[0];
				const float4& line1 = shadowAnchorDiagnostics.values[1];
				const float4& line2 = shadowAnchorDiagnostics.values[2];
				const float4& line3 = shadowAnchorDiagnostics.values[3];
				const float4& line4 = shadowAnchorDiagnostics.values[4];
				const float4& line5 = shadowAnchorDiagnostics.values[5];
				const float4& line6 = shadowAnchorDiagnostics.values[6];

				ImGui::Text("%s", T(TKEY("shadow_anchor_view_depth"), "view depth / fade ratio / fade factor / cascade select"));
				ImGui::Text("  %.3f  %.4f  %.4f  %.4f", line0.x, line0.y, line0.z, line0.w);
				ImGui::Text("%s", T(TKEY("shadow_anchor_shadow"), "raw VSM / final shadow / detailed shadow / beyond range"));
				ImGui::Text("  %.4f  %.4f  %.4f  %.0f", line1.x, line1.y, line1.z, line1.w);
				ImGui::Text("%s", T(TKEY("shadow_anchor_light_space0"), "raw light space 0 (x, y, z) / covered"));
				ImGui::Text("  (%.4f, %.4f, %.4f)  %.0f", line2.x, line2.y, line2.z, line2.w);
				ImGui::Text("%s", T(TKEY("shadow_anchor_light_space1"), "raw light space 1 (x, y, z) / covered"));
				ImGui::Text("  (%.4f, %.4f, %.4f)  %.0f", line3.x, line3.y, line3.z, line3.w);
				ImGui::Text("%s", T(TKEY("shadow_anchor_splits"), "splits: start (x, y) / end (x, y)"));
				ImGui::Text("  (%.1f, %.1f)  (%.1f, %.1f)", line4.x, line4.y, line4.z, line4.w);
				ImGui::Text("%s", T(TKEY("shadow_anchor_camera"), "b12 camera / primary cascade"));
				ImGui::Text("  (%.1f, %.1f, %.1f)  %.0f", line5.x, line5.y, line5.z, line5.w);
				ImGui::Text("%s", T(TKEY("shadow_anchor_flags"), "cascades blended / anchor valid / directional shadows this frame / cascades used"));
				ImGui::Text("  %.0f  %.0f  %.0f  %.0f", line6.x, line6.y, line6.z, line6.w);
				if (line6.w < 0.5f) {
					ImGui::TextColored(ImVec4(1.0f, 0.6f, 0.2f, 1.0f), "%s", T(TKEY("shadow_anchor_no_cascade_used"),
						"no cascade was read: the point is outside the footprint of every cascade the production would have sampled, so the map says nothing about it"));
				}

				// The composition the production applies, spelled out: the final shadow IS
				// the raw reading weighted by the fade, and the panel prints both so a
				// disagreement is visible rather than inferred.
				const float composed = line1.y - (1.0f - line0.z) * (1.0f - line1.x);
				ImGui::Text("%s", T(TKEY("shadow_anchor_composition"), "final = lerp(1, raw VSM, fade factor) - recomposed here"));
				ImGui::Text("  %.4f  (production: %.4f)", composed, line1.y);

				if (line6.z < 0.5f) {
					ImGui::TextColored(ImVec4(1.0f, 0.6f, 0.2f, 1.0f), "%s", T(TKEY("shadow_anchor_no_directional"),
						"the scene had no directional shadows on that frame: the production returns fully lit WITHOUT reading the map, so the raw VSM above is the map's leftover, not the production's number"));
				}
				if (line1.w > 0.5f) {
					ImGui::TextColored(ImVec4(1.0f, 0.6f, 0.2f, 1.0f), "%s", T(TKEY("shadow_anchor_beyond_range"),
						"past the last cascade: the production returns fully lit without reading the map, and the fade has nothing to fade"));
				}

				// WHEN the numbers were measured. The frame the probe ran on is a
				// CONSUMER frame - it says when the numbers were read, not when the map
				// behind them was produced.
				ImGui::Text("%s", T(TKEY("shadow_anchor_frame"), "measured on frame"));
				ImGui::Text("  %u", shadowAnchorDiagnostics.valuesFrame);

				// The producers' own frames, where a producer recorded one. The shadow map
				// is produced by the volumetric shadow feature and the light data by the
				// deferred pass; both record the frame they wrote their output on. The
				// engine's per frame block (b12) has no such record here, so the panel
				// does not claim one for it.
				ImGui::Text("%s", T(TKEY("shadow_anchor_producers"), "producer frames"));
				if (globals::features::volumetricShadows.shadowMapFrame > 0) {
					ImGui::Text("  %s %u", T(TKEY("shadow_anchor_producer_map"), "shadow map written on frame"), globals::features::volumetricShadows.shadowMapFrame);
				} else {
					ImGui::TextColored(ImVec4(1.0f, 0.6f, 0.2f, 1.0f), "  %s", T(TKEY("shadow_anchor_producer_map_none"),
						"shadow map: no frame recorded - the volumetric shadow feature has not written one this session"));
				}
				if (globals::deferred && globals::deferred->directionalShadowLightFrame > 0) {
					ImGui::Text("  %s %u", T(TKEY("shadow_anchor_producer_light"), "directional shadow data uploaded on frame"), globals::deferred->directionalShadowLightFrame);
				} else {
					ImGui::TextColored(ImVec4(1.0f, 0.6f, 0.2f, 1.0f), "  %s", T(TKEY("shadow_anchor_producer_light_none"),
						"directional shadow data: no frame recorded - the deferred pass has not uploaded it this session"));
				}
			}
		}
	}

	}
}

bool GPUParticles::IsOverlayVisible() const
{
	// The anchor's marker is an overlay of its own: it has to be on screen even
	// when no emitter is attached, because the anchor may well sit on a world
	// point that no emitter follows at all.
	if (shadowAnchorDiagnostics.captured) {
		return true;
	}

	for (const auto& definition : emitters) {
		if (definition.attachNode) {
			return true;
		}
	}
	return false;
}

void GPUParticles::CaptureShadowAnchor()
{
	// The eye the draw used this frame, and the matrices it projected with.
	// Both are the ones the production used, so the anchor is placed by the same
	// camera the shadow's numbers will be measured with.
	//
	// Every failure below leaves the anchor with NO source at all, rather than
	// with a stale one: a capture that did not happen must not leave the panel
	// claiming a source that is no longer there.
	const auto fail = [this]() {
		shadowAnchorDiagnostics.captured = false;
		shadowAnchorDiagnostics.haveValues = false;
		shadowAnchorDiagnostics.source = static_cast<int>(ShadowAnchorSource::None);
		shadowAnchorDiagnostics.emitterIndex = -1;
		shadowAnchorDiagnostics.following = false;
		shadowAnchorDiagnostics.nodeValid = false;
		shadowAnchorDiagnostics.sourceLabel.clear();
		shadowAnchorDiagnostics.emitterFile.clear();
	};

	if (!lastPerFrameValid) {
		fail();
		return;
	}

	// The camera's forward direction: the third ROW of the view matrix. The
	// engine's matrices are row major and the shader multiplies them as
	// mul(matrix, vector), which for a row major matrix is the row vector
	// product - so the view space Z of a point is its distance in front of the
	// camera, and the third row of the view matrix IS the camera's forward
	// axis.
	const float4x4& view = lastPerFrame.cameraView;
	float3 forward = float3(view.m[2][0], view.m[2][1], view.m[2][2]);
	const float length = sqrt(forward.x * forward.x + forward.y * forward.y + forward.z * forward.z);
	if (length < 1e-4f) {
		// A degenerate view matrix would put the anchor at the eye, which is not a
		// point the shadow can say anything about.
		fail();
		logger::warn("[GPU Particles] The anchor was not captured: the camera's view matrix is degenerate");
		return;
	}
	forward /= length;

	// The engine's own projection, applied the way the shader applies it, so the
	// anchor's position can be CHECKED rather than assumed: a point in front of
	// the camera has a positive clip W, and one behind it has a negative one.
	// The direction is therefore flipped if the first guess lands behind the
	// camera - which is what a different matrix convention would produce.
	const auto clipW = [this](const float3& a_point) {
		const float4x4& matrix = lastPerFrame.cameraViewProj;
		const float x = a_point.x - lastCameraPos.x;
		const float y = a_point.y - lastCameraPos.y;
		const float z = a_point.z - lastCameraPos.z;
		const float w = x * matrix.m[3][0] + y * matrix.m[3][1] + z * matrix.m[3][2] + matrix.m[3][3];
		return w;
	};

	const float distance = std::clamp(shadowAnchorDiagnostics.anchorDistance, 1.0f, 100000.0f);
	float3 anchor = lastCameraPos + forward * distance;
	if (clipW(anchor) <= 0.0f) {
		forward = -forward;
		anchor = lastCameraPos + forward * distance;
	}
	if (clipW(anchor) <= 0.0f) {
		fail();
		logger::warn("[GPU Particles] The anchor was not captured: the camera's projection does not put it in front of the camera");
		return;
	}

	shadowAnchorDiagnostics.anchorWorld = anchor;
	shadowAnchorDiagnostics.enabled = true;
	anchorProbeFailed = false;
	anchorProbePending = false;
	shadowAnchorDiagnostics.captured = true;
	shadowAnchorDiagnostics.haveValues = false;
	shadowAnchorDiagnostics.valuesFrame = 0;
	// A NEW point: the measurements of the old one do not describe this one.
	++shadowAnchorDiagnostics.revision;
	// The eye-and-distance capture is one fixed world point, and it is not bound to
	// anything: it stays where it was put, even though the eye moves on.
	shadowAnchorDiagnostics.source = static_cast<int>(ShadowAnchorSource::EyeForward);
	shadowAnchorDiagnostics.emitterIndex = -1;
	shadowAnchorDiagnostics.following = false;
	shadowAnchorDiagnostics.nodeValid = false;
	shadowAnchorDiagnostics.sourceLabel.clear();
	shadowAnchorDiagnostics.emitterFile.clear();
	logger::info("[GPU Particles] The fixed world anchor was captured at ({:.1f}, {:.1f}, {:.1f}), {:.1f} units in front of the eye",
		shadowAnchorDiagnostics.anchorWorld.x,
		shadowAnchorDiagnostics.anchorWorld.y,
		shadowAnchorDiagnostics.anchorWorld.z,
		distance);
}

/**
 * @brief Puts the anchor at the selected emitter's resolved world origin.
 * @details The cloud's centre is not the INI's Position field: it is whatever the
 * emitter really resolves to this frame - a node's pivot when the emitter is
 * attached to one, the panel's source override when it is on, the INI position
 * otherwise, and the player's reference position when it follows the player.
 * ResolveWorldOrigin() is that decision, already made once per frame by the draw,
 * so the anchor is placed by the same call rather than by a second, parallel one.
 *
 * The result is a FIXED world point. An emitter that follows the player keeps
 * moving and the anchor does not - that is the whole point of an anchor. To
 * measure a point that moves with a node, bind to the node instead.
 */
void GPUParticles::PlaceShadowAnchorAtEmitterOrigin()
{
	if (emitters.empty()) {
		logger::warn("[GPU Particles] The anchor was not placed: no emitter is loaded");
		return;
	}

	const int index = std::clamp(anchorEmitterIndex, 0, static_cast<int>(emitters.size()) - 1);
	const auto& definition = emitters[index];
	const float3 origin = ResolveWorldOrigin(definition);

	shadowAnchorDiagnostics.anchorWorld = origin;
	shadowAnchorDiagnostics.enabled = true;
	anchorProbeFailed = false;
	anchorProbePending = false;
	shadowAnchorDiagnostics.captured = true;
	shadowAnchorDiagnostics.haveValues = false;
	shadowAnchorDiagnostics.valuesFrame = 0;
	// A NEW point: the measurements of the old one do not describe this one.
	++shadowAnchorDiagnostics.revision;
	shadowAnchorDiagnostics.source = static_cast<int>(ShadowAnchorSource::EmitterOrigin);
	shadowAnchorDiagnostics.emitterIndex = index;
	shadowAnchorDiagnostics.following = false;
	shadowAnchorDiagnostics.nodeValid = false;
	shadowAnchorDiagnostics.sourceLabel = definition.name + " [" + definition.fileName + "]";
	shadowAnchorDiagnostics.emitterFile = definition.fileName;

	logger::info("[GPU Particles] The fixed world anchor was placed at the cloud centre of emitter[{}]='{}' ({:.1f}, {:.1f}, {:.1f}); it stays there while the emitter may move on",
		index, definition.fileName, origin.x, origin.y, origin.z);
}

/**
 * @brief Binds the anchor to the selected emitter's resolved engine node.
 * @details The anchor then follows that node: the node's own world transform is
 * read on the CPU every frame, so an animated or parented node carries the anchor
 * with it. No GPU read back is involved - the node's transform is engine state,
 * not a buffer the GPU has to answer for.
 *
 * An emitter whose attachment did NOT resolve has no node to follow. Binding it
 * anyway would mean following the INI or the player source instead, which is a
 * different point than the one the panel names - so the press is refused and the
 * anchor keeps the source it had.
 */
void GPUParticles::BindShadowAnchorToEmitterNode()
{
	if (emitters.empty()) {
		logger::warn("[GPU Particles] The anchor was not bound: no emitter is loaded");
		return;
	}

	const int index = std::clamp(attachTargetEmitter, 0, static_cast<int>(emitters.size()) - 1);
	const auto& definition = emitters[index];
	if (!definition.attachNode) {
		logger::warn("[GPU Particles] The anchor was not bound: emitter '{}' has no resolved node ({}); the anchor keeps the source it had",
			definition.fileName, definition.attachLabel);
		return;
	}

	// The node's own anchor point - the same one the emitter spawns from, so the
	// anchor sits exactly where the cloud does.
	RE::NiPoint3 position = definition.attachNode->world.translate;
	if (definition.attachAnchor == static_cast<int>(AttachAnchor::BoundsCentre)) {
		position = definition.attachNode->worldBound.center;
	}

	shadowAnchorDiagnostics.anchorWorld = float3(position.x, position.y, position.z);
	shadowAnchorDiagnostics.enabled = true;
	anchorProbeFailed = false;
	anchorProbePending = false;
	shadowAnchorDiagnostics.captured = true;
	shadowAnchorDiagnostics.haveValues = false;
	shadowAnchorDiagnostics.valuesFrame = 0;
	// The anchor JUMPED onto the node: it is a different point than the one
	// the old measurements describe.
	++shadowAnchorDiagnostics.revision;
	shadowAnchorDiagnostics.source = static_cast<int>(ShadowAnchorSource::EmitterNode);
	shadowAnchorDiagnostics.emitterIndex = index;
	shadowAnchorDiagnostics.following = true;
	shadowAnchorDiagnostics.nodeValid = true;
	shadowAnchorDiagnostics.sourceLabel = definition.attachLabel;
	shadowAnchorDiagnostics.emitterFile = definition.fileName;

	logger::info("[GPU Particles] The fixed world anchor now follows the node of emitter[{}]='{}' ({}) at ({:.1f}, {:.1f}, {:.1f})",
		index, definition.fileName, definition.attachLabel, position.x, position.y, position.z);
}

/**
 * @brief Moves the anchor onto its node, when it is bound to one and following.
 * @details The only thing this does is read the node's world transform and write
 * the anchor's position, so it costs nothing and needs no GPU round trip. It is
 * called before the probe uploads the anchor and before the overlay draws the
 * marker, so both see the same position.
 *
 * A node that cannot be resolved leaves the anchor exactly where it was and
 * clears nodeValid. It never falls back to the player or to the origin: a silent
 * jump would make the numbers describe a point that is not the one on screen,
 * which is the one thing this diagnostic must not do.
 */
void GPUParticles::UpdateShadowAnchorFollow()
{
	auto& diagnostics = shadowAnchorDiagnostics;
	if (diagnostics.source != static_cast<int>(ShadowAnchorSource::EmitterNode)) {
		return;
	}

	if (diagnostics.emitterIndex < 0 || diagnostics.emitterIndex >= static_cast<int>(emitters.size())) {
		// The emitter list was rebuilt and the bound emitter is not in it any more.
		diagnostics.nodeValid = false;
		return;
	}

	const auto& definition = emitters[diagnostics.emitterIndex];
	if (!diagnostics.emitterFile.empty() && definition.fileName != diagnostics.emitterFile) {
		// The list was rebuilt and the ORDER changed, so this index now names a
		// DIFFERENT emitter. Following its node would move the anchor onto
		// somebody else's object, which is exactly the kind of silent jump this
		// diagnostic must not make.
		diagnostics.nodeValid = false;
		return;
	}

	if (!definition.attachNode) {
		diagnostics.nodeValid = false;
		return;
	}

	diagnostics.nodeValid = true;
	if (!diagnostics.following) {
		// Frozen: the anchor keeps the position it had, which is what makes it
		// measurable while the camera only turns.
		return;
	}

	RE::NiPoint3 position = definition.attachNode->world.translate;
	if (definition.attachAnchor == static_cast<int>(AttachAnchor::BoundsCentre)) {
		position = definition.attachNode->worldBound.center;
	}
	diagnostics.anchorWorld = float3(position.x, position.y, position.z);
}

/**
 * @brief Stops the follow and keeps the anchor's current position.
 * @details The binding is kept, so the panel still names the node and the follow
 * can be resumed. Freezing is how a point that moves is measured: the anchor
 * stops moving, the camera keeps turning, and the numbers then describe one
 * fixed world position.
 */
void GPUParticles::FreezeShadowAnchor()
{
	if (shadowAnchorDiagnostics.source != static_cast<int>(ShadowAnchorSource::EmitterNode)) {
		return;
	}

	shadowAnchorDiagnostics.following = false;
	logger::info("[GPU Particles] The fixed world anchor stopped following its node and stays at ({:.1f}, {:.1f}, {:.1f})",
		shadowAnchorDiagnostics.anchorWorld.x, shadowAnchorDiagnostics.anchorWorld.y, shadowAnchorDiagnostics.anchorWorld.z);
}

/**
 * @brief Starts following the bound node again.
 * @details The anchor jumps back onto the node's current position, which is where
 * it was when it was frozen.
 */
void GPUParticles::ResumeShadowAnchorFollow()
{
	if (shadowAnchorDiagnostics.source != static_cast<int>(ShadowAnchorSource::EmitterNode)) {
		return;
	}

	shadowAnchorDiagnostics.following = true;
	UpdateShadowAnchorFollow();
	// The anchor JUMPED back onto its node: it is a different point than the
	// one the old measurements describe.
	++shadowAnchorDiagnostics.revision;
	logger::info("[GPU Particles] The fixed world anchor follows its node again, at ({:.1f}, {:.1f}, {:.1f})",
		shadowAnchorDiagnostics.anchorWorld.x, shadowAnchorDiagnostics.anchorWorld.y, shadowAnchorDiagnostics.anchorWorld.z);
}

/**
 * @brief Drops the node binding; the anchor stays a fixed point where it is.
 * @details The position is kept, so the numbers that were measured at it stay
 * meaningful - only the binding and the following are gone.
 */
void GPUParticles::ReleaseShadowAnchorFollow()
{
	if (shadowAnchorDiagnostics.source != static_cast<int>(ShadowAnchorSource::EmitterNode)) {
		return;
	}

	shadowAnchorDiagnostics.following = false;
	shadowAnchorDiagnostics.nodeValid = false;
	shadowAnchorDiagnostics.source = static_cast<int>(ShadowAnchorSource::None);
	shadowAnchorDiagnostics.emitterIndex = -1;
	shadowAnchorDiagnostics.sourceLabel.clear();
	shadowAnchorDiagnostics.emitterFile.clear();
	logger::info("[GPU Particles] The fixed world anchor was released from its node and stays at ({:.1f}, {:.1f}, {:.1f})",
		shadowAnchorDiagnostics.anchorWorld.x, shadowAnchorDiagnostics.anchorWorld.y, shadowAnchorDiagnostics.anchorWorld.z);
}

void GPUParticles::RunShadowAnchorProbe()
{
	auto context = globals::d3d::context;
	if (!context || !anchorProbeVS || !anchorProbePS || !anchorProbeBuffer || !anchorProbeStaging ||
		!anchorProbeTarget || !anchorProbeCB || !anchorProbeBuffer->uav || !anchorProbeTarget->rtv) {
		return;
	}

	// The anchor, uploaded to the probe.
	const float3 anchor = shadowAnchorDiagnostics.anchorWorld;
	anchorProbeCB->Update(float4(anchor.x, anchor.y, anchor.z, 1.0f));

	// The shadow input the probe measures: the view bound at the shadow map's
	// slot, which is the view the PARTICLES read - the particle pass bound it
	// a moment ago, and the probe runs inside that pass.
	//
	// Its IDENTITY is recorded, not just its existence: the existence of a
	// member texture says nothing about which view the particles actually
	// read, and the two are not guaranteed to be the same resource. The view
	// pointer, its mip range and the producer's generation together say what
	// was measured (docs/issues/camera-space-saga.md, §41).
	const auto shadowMapView = ParticleLighting::CaptureDirectionalShadowMap(context);

	const ShadowAvailability availability = EvaluateShadowAvailability(shadowMapView.Get());
	shadowAnchorDiagnostics.inputAvailability = availability;
	shadowAnchorDiagnostics.inputView = shadowMapView.Get();
	shadowAnchorDiagnostics.inputMostDetailedMip = 0;
	shadowAnchorDiagnostics.inputMipLevels = 0;
	shadowAnchorDiagnostics.inputViewDimension = 0;
	if (shadowMapView) {
		D3D11_SHADER_RESOURCE_VIEW_DESC viewDesc{};
		shadowMapView->GetDesc(&viewDesc);
		shadowAnchorDiagnostics.inputViewDimension = static_cast<uint32_t>(viewDesc.ViewDimension);
		if (viewDesc.ViewDimension == D3D11_SRV_DIMENSION_TEXTURE2D) {
			shadowAnchorDiagnostics.inputMostDetailedMip = viewDesc.Texture2D.MostDetailedMip;
			shadowAnchorDiagnostics.inputMipLevels = viewDesc.Texture2D.MipLevels;
		}
	}
	shadowAnchorDiagnostics.inputGeneration = globals::features::volumetricShadows.shadowMapGeneration;

	// The ONE decision the anchor probe makes. The input has to be there for the
	// probe to run at all, and the same rule decides whether a completed
	// measurement may be shown (GPUParticlesShadowAnchorDecision.h).
	const GPUParticlesShadowAnchor::ShadowAnchorDecision decision = GPUParticlesShadowAnchor::DecideShadowAnchor(
		ShadowAnchorInputOf(availability),
		ShadowAnchorInputOf(lastFrameShadowAvailability),
		true);

	if (!decision.maySubmit) {
		// The input is not there, so there is no shadow to measure. The probe
		// is NOT run: a shadow map that is not bound reads as zero moments,
		// and the bound reads zero moments as FULLY OCCLUDED, so publishing
		// that would publish the map's absence as a shadow.
		shadowAnchorDiagnostics.haveValues = false;
		return;
	}

	// The probe's own bindings. The four it READS - the shared data block (b5),
	// the engine's per frame block (b12), the shadow map (t18) and the
	// directional shadow data (t98) - are already bound by the particle pass
	// above, and they are the very same four the production shadow path reads.
	// The probe adds only what is its own: the anchor block at b0, the sampler
	// the shadow map is read with, and the UAV the numbers are published into.
	ScopedPixelConstantBufferSlot anchorConstantSlot(context, 0);
	ID3D11Buffer* anchorBuffers[] = { anchorProbeCB->CB() };
	context->PSSetConstantBuffers(0, 1, anchorBuffers);

	ScopedPixelSamplerSlot anchorSamplerSlot(context, 0);
	ID3D11SamplerState* anchorSampler = linearClampSampler.get();
	context->PSSetSamplers(0, 1, &anchorSampler);

	// The shaders the pass had bound, so they can be put back: the probe is not
	// the last thing this pass does, and the engine's own pass after it must not
	// inherit the probe's shaders.
	winrt::com_ptr<ID3D11VertexShader> previousVS;
	winrt::com_ptr<ID3D11PixelShader> previousPS;
	context->VSGetShader(previousVS.put(), nullptr, nullptr);
	context->PSGetShader(previousPS.put(), nullptr, nullptr);

	// The one pixel target and the one pixel draw.
	//
	// The viewport is saved and put back: the probe changes it, and the pass
	// that comes after this one may rely on the one it found.
	UINT viewportCount = 0;
	context->RSGetViewports(&viewportCount, nullptr);
	std::vector<D3D11_VIEWPORT> savedViewports(viewportCount);
	if (viewportCount > 0)
		context->RSGetViewports(&viewportCount, savedViewports.data());

	ID3D11RenderTargetView* anchorTargets[] = { anchorProbeTarget->rtv.get() };
	context->OMSetRenderTargets(1, anchorTargets, nullptr);
	D3D11_VIEWPORT anchorViewport{};
	anchorViewport.Width = 1.0f;
	anchorViewport.Height = 1.0f;
	anchorViewport.MaxDepth = 1.0f;
	context->RSSetViewports(1, &anchorViewport);

	// The UAV a PIXEL shader writes to is an OUTPUT MERGER slot, not a pixel
	// stage slot of its own - D3D11 has no PSSetUnorderedAccessViews. The slot
	// is ONE, not zero: in a pixel shader the UAV registers share their name
	// space with the render target outputs, so u0 belongs to SV_Target0 and a
	// UAV has to start at u1. The clip probe uses u1 and u2 for the same reason.
	const UINT unwritten[4] = { 0xffffffff, 0xffffffff, 0xffffffff, 0xffffffff };
	context->ClearUnorderedAccessViewUint(anchorProbeBuffer->uav.get(), unwritten);
	ID3D11UnorderedAccessView* anchorViews[] = { anchorProbeBuffer->uav.get() };
	context->OMSetRenderTargetsAndUnorderedAccessViews(D3D11_KEEP_RENDER_TARGETS_AND_DEPTH_STENCIL, nullptr, nullptr, 1, 1, anchorViews, nullptr);

	winrt::com_ptr<ID3D11RasterizerState> previousRasterizer;
	winrt::com_ptr<ID3D11DepthStencilState> previousDepth;
	UINT previousStencilReference = 0;
	context->RSGetState(previousRasterizer.put());
	context->OMGetDepthStencilState(previousDepth.put(), &previousStencilReference);
	context->RSSetState(nullptr);
	context->OMSetDepthStencilState(nullptr, 0);
	context->VSSetShader(anchorProbeVS.get(), nullptr, 0);
	context->PSSetShader(anchorProbePS.get(), nullptr, 0);
	D3D11_PRIMITIVE_TOPOLOGY previousTopology;
	context->IAGetPrimitiveTopology(&previousTopology);
	context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
	context->Draw(3, 0);
	context->IASetPrimitiveTopology(previousTopology);
	context->RSSetState(previousRasterizer.get());
	context->OMSetDepthStencilState(previousDepth.get(), previousStencilReference);

	// The payload cannot be copied while it is still bound as an output.
	ID3D11UnorderedAccessView* noAnchorViews[] = { nullptr };
	context->OMSetRenderTargetsAndUnorderedAccessViews(D3D11_KEEP_RENDER_TARGETS_AND_DEPTH_STENCIL, nullptr, nullptr, 1, 1, noAnchorViews, nullptr);

	// The shaders the pass had, back.
	context->VSSetShader(previousVS.get(), nullptr, 0);
	context->PSSetShader(previousPS.get(), nullptr, 0);

	// The target, unbound again: the particle pass has already finished drawing.
	ID3D11RenderTargetView* noTargets[] = { nullptr };
	context->OMSetRenderTargets(1, noTargets, nullptr);

	// The viewport, back to what the pass found.
	if (viewportCount > 0)
		context->RSSetViewports(viewportCount, savedViewports.data());

	// The copy into the staging mirror. It is a GPU side copy: nothing waits for
	// it here, and the read back below asks for the numbers without blocking.
	context->CopyResource(anchorProbeStaging->resource.get(), anchorProbeBuffer->resource.get());
	anchorProbePending = true;
	// The frame the numbers were MEASURED on, not the frame they are read back
	// on: the copy reaches the GPU later, and the read back can be a frame or
	// more behind it.
	anchorProbeFrame = frameIndex;
	anchorProbeWorld = anchor;
	anchorProbeMapFrame = globals::features::volumetricShadows.shadowMapFrame;
	anchorProbeLightFrame = globals::deferred ? globals::deferred->directionalShadowLightFrame : 0;
}

void GPUParticles::ReadBackShadowAnchor()
{
	auto context = globals::d3d::context;
	if (!context || !anchorProbeStaging || !anchorProbePending)
		return;

	D3D11_MAPPED_SUBRESOURCE mapped{};
	// DO_NOT_WAIT: the copy may not have reached the GPU yet, and a blocking Map
	// here would stall the CPU on the GPU every time the probe ran
	// (docs/issues/performance.md).
	const HRESULT hr = context->Map(anchorProbeStaging->resource.get(), 0, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &mapped);
	if (hr == S_OK) {
		// The shadow input's availability RIGHT NOW. The numbers were measured
		// a frame or more ago, and the input may have gone away in between: a
		// read back that arrives after that must not put an old valid reading
		// back on the panel as if it were current.
		const auto shadowMapView = ParticleLighting::CaptureDirectionalShadowMap(context);
		const ShadowAvailability availability = EvaluateShadowAvailability(shadowMapView.Get());
		std::memcpy(shadowAnchorDiagnostics.values, mapped.pData, sizeof(shadowAnchorDiagnostics.values));
		context->Unmap(anchorProbeStaging->resource.get(), 0);
		bool finite = true;
		for (const auto& value : shadowAnchorDiagnostics.values)
			finite = finite && std::isfinite(value.x) && std::isfinite(value.y) && std::isfinite(value.z) && std::isfinite(value.w);
		// The numbers are a shadow only when the input they were measured from
		// was there - both when it was measured AND now. A read back that
		// arrives after the input went away must not put an old valid reading
		// back on the panel as if it were current.
		//
		// The decision is the SAME one the submission gate uses
		// (GPUParticlesShadowAnchorDecision.h), so the two cannot disagree
		// about what a missing input means.
		const bool dataValid = finite && shadowAnchorDiagnostics.values[6].y == 1.0f;
		const GPUParticlesShadowAnchor::ShadowAnchorDecision decision = GPUParticlesShadowAnchor::DecideShadowAnchor(
			ShadowAnchorInputOf(availability),
			ShadowAnchorInputOf(lastFrameShadowAvailability),
			dataValid);
		shadowAnchorDiagnostics.haveValues = decision.mayDisplay;
		// A read back that produced nothing usable is a failure of the READ
		// BACK. A missing input is not: the probe is simply not run, and it
		// runs again as soon as the input is there.
		anchorProbeFailed = decision.gpuFailure;
		shadowAnchorDiagnostics.valuesFrame = anchorProbeFrame;
		shadowAnchorDiagnostics.mapFrame = anchorProbeMapFrame;
		shadowAnchorDiagnostics.lightFrame = anchorProbeLightFrame;
		shadowAnchorDiagnostics.sampleWorld = anchorProbeWorld;
		anchorProbePending = false;
		return;
	}

	if (hr == DXGI_ERROR_WAS_STILL_DRAWING) {
		// Not ready yet: the copy is still on its way. The next frame reads it.
		return;
	}

	// Anything else is a failure that will not fix itself, and a read back that
	// cannot work is not worth retrying every frame.
	logger::warn("[GPU Particles] The fixed world anchor read back failed (hr=0x{:08x}); the anchor readout is switched off", static_cast<uint32_t>(hr));
	anchorProbePending = false;
	anchorProbeFailed = true;
	shadowAnchorDiagnostics.enabled = false;
	shadowAnchorDiagnostics.haveValues = false;
}

void GPUParticles::DrawShadowAnchorReadout()
{
	GPUParticlesUtilityProbe::DrawReadout();
	const auto& diagnostic = shadowAnchorDiagnostics;
	ImGui::TextUnformatted(T(TKEY("shadow_anchor_readout"), "Fixed world anchor - read only"));
	ImGui::Text("%s: (%.1f, %.1f, %.1f)", T(TKEY("shadow_anchor_world"), "anchor world position"),
		diagnostic.anchorWorld.x, diagnostic.anchorWorld.y, diagnostic.anchorWorld.z);
	const char* status = anchorProbeFailed ? T(TKEY("shadow_anchor_failed"), "Unavailable: GPU readback failed or probe did not publish valid data; place or bind to retry") :
		!diagnostic.enabled ? T(TKEY("shadow_anchor_disabled"), "Unavailable: measurement disabled") :
		!anchorProbeVS || !anchorProbePS ? T(TKEY("shadow_anchor_no_shader"), "Unavailable: anchor probe shader missing") :
		lastFrameShadowAvailability != ShadowAvailability::Available ? T(TKEY("shadow_anchor_input_unavailable"), "Unavailable: the shadow map or the directional shadow data is not there, so there is no shadow to measure") :
		anchorProbePending ? T(TKEY("shadow_anchor_pending"), "Waiting: GPU copy pending (nonblocking)") :
		!diagnostic.haveValues ? T(TKEY("shadow_anchor_no_sample"), "Waiting: next particle pass measurement") :
		T(TKEY("shadow_anchor_ready"), "Latest completed GPU sample");
	ImGui::TextWrapped("%s", status);
	// The shadow input the probe measured, by IDENTITY: which view it was,
	// which part of it, and which generation of the map. The existence of a
	// member texture is not that - it says nothing about what the particles
	// actually read.
	ImGui::Text("%s: %s", T(TKEY("shadow_anchor_input_view"), "shadow input view / mip range / generation"),
		diagnostic.inputView
			? std::format("{:p} / mip {}..{} / gen {}", diagnostic.inputView,
				diagnostic.inputMostDetailedMip,
				diagnostic.inputMostDetailedMip + (diagnostic.inputMipLevels ? diagnostic.inputMipLevels - 1 : 0),
				diagnostic.inputGeneration).c_str()
			: T(TKEY("shadow_anchor_input_none"), "none"));
	const bool valid = diagnostic.haveValues;
	const auto& values = diagnostic.values;
	const char* unavailable = T(TKEY("shadow_anchor_unavailable"), "N/A (no completed sample)");
	ImGui::Text("%s: %s", T(TKEY("shadow_anchor_light_space0"), "raw light space 0 (x, y, z) / covered"),
		valid ? std::format("({:.4f}, {:.4f}, {:.4f}) / {:.0f}", values[2].x, values[2].y, values[2].z, values[2].w).c_str() : unavailable);
	ImGui::Text("%s: %s", T(TKEY("shadow_anchor_light_space1"), "raw light space 1 (x, y, z) / covered"),
		valid ? std::format("({:.4f}, {:.4f}, {:.4f}) / {:.0f}", values[3].x, values[3].y, values[3].z, values[3].w).c_str() : unavailable);
	ImGui::Text("%s: %s", T(TKEY("shadow_anchor_compact_values"), "Raw VSM / Fade factor / Final shadow"),
		valid ? std::format("{:.4f} / {:.4f} / {:.4f}", values[1].x, values[0].z, values[1].y).c_str() : unavailable);
	if (valid && values[6].z < 0.5f)
		ImGui::TextWrapped("%s", T(TKEY("shadow_anchor_overlay_no_directional"), "No directional shadows: raw map is leftover data; production final shadow is fully lit"));
	ImGui::Text("%s: %s", T(TKEY("shadow_anchor_sample_age"), "Sample frame / age (frames)"),
		valid ? std::format("{} / {}", diagnostic.valuesFrame, frameIndex - diagnostic.valuesFrame).c_str() : unavailable);
	ImGui::Text("%s: %s", T(TKEY("shadow_anchor_producers"), "producer frames"),
		valid ? std::format("map={} light={} (0=N/A)", diagnostic.mapFrame, diagnostic.lightFrame).c_str() : unavailable);
	if (valid)
		ImGui::Text("%s: (%.1f, %.1f, %.1f)", T(TKEY("shadow_anchor_sample_world"), "Sample world point"),
			diagnostic.sampleWorld.x, diagnostic.sampleWorld.y, diagnostic.sampleWorld.z);
}

void GPUParticles::DrawOverlay()
{
	// Yellow = the CPU projection of the attached node through the matrices this feature uploads.
	// White  = the GPU's own report: the vertex shader publishes the quad centre's NDC (before the
	//          billboard expansion) and the pixel shader stores it in the probe buffer, so this is
	//          literally where the GPU drew the sprite centre. If those two crosses separate, the
	//          draw is not using the transform we think it is; if they coincide, the sprite is where
	//          we think and anything else on screen is a different draw.
	//
	// Cyan   = the fixed world anchor: the one world point the shadow numbers below are measured
	//          at. It is drawn only while it is in front of the camera and inside the frame - a
	//          point behind the camera has no screen position at all, and a marker drawn for one
	//          would sit somewhere the anchor is not.
	//
	// The earlier engine-function cross has been removed: NiCamera::WorldPtToScreenPt3 was drawn
	// with the wrong y convention, which only produced a misleading red cross on the floor.
	if (!settings.Enabled || (!showDebugOverlay && !shadowAnchorDiagnostics.captured)) {
		return;
	}

	// The anchor follows its node, so its position is refreshed here: the marker has
	// to sit on the node's CURRENT place, not on the one it had last frame.
	UpdateShadowAnchorFollow();
	if (shadowAnchorDiagnostics.captured) {
		ImGui::SetNextWindowPos(ImVec2(16.0f, 80.0f), ImGuiCond_Always);
		ImGui::SetNextWindowBgAlpha(0.88f);
		ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
		ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0.02f, 0.02f, 0.02f, 1.0f));
		if (ImGui::Begin("##GPUParticlesAnchorReadout", nullptr,
			ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize |
			ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoFocusOnAppearing)) {
			DrawShadowAnchorReadout();
		}
		ImGui::End();
		ImGui::PopStyleColor(2);
	}

	const ImVec2 size = ImGui::GetIO().DisplaySize;
	ImDrawList* drawList = ImGui::GetBackgroundDrawList();
	if (!drawList || size.x <= 1.0f || size.y <= 1.0f) {
		return;
	}

	const EmitterDefinition* attached = nullptr;
	for (const auto& definition : emitters) {
		if (definition.attachNode) {
			attached = &definition;
			break;
		}
	}

	constexpr ImU32 kOurs = IM_COL32(255, 230, 0, 255);    // CPU projection, our matrices
	constexpr ImU32 kGpu = IM_COL32(255, 255, 255, 255);    // GPU report, quad centre
	constexpr ImU32 kAnchor = IM_COL32(0, 220, 255, 255);  // the fixed world anchor

	auto cross = [&](float a_x, float a_y, ImU32 a_color, float a_arm) {
		drawList->AddLine(ImVec2(a_x - a_arm, a_y), ImVec2(a_x + a_arm, a_y), a_color, 2.0f);
		drawList->AddLine(ImVec2(a_x, a_y - a_arm), ImVec2(a_x, a_y + a_arm), a_color, 2.0f);
		drawList->AddCircle(ImVec2(a_x, a_y), a_arm * 0.6f, a_color, 24, 1.0f);
	};

	// The anchor marker. The projection is the one the production uses - the
	// matrices this feature uploaded - through the very same helper the node
	// cross uses, so the marker is where the anchor is for the camera the
	// numbers are measured with.
	bool anchorOnScreen = false;
	float2 anchorPx(0.0f, 0.0f);
	if (shadowAnchorDiagnostics.captured && lastPerFrameValid) {
		const float3 eye(lastPerFrame.cameraPosAdjust.x, lastPerFrame.cameraPosAdjust.y, lastPerFrame.cameraPosAdjust.z);
		const float3 rel(shadowAnchorDiagnostics.anchorWorld.x - eye.x,
			shadowAnchorDiagnostics.anchorWorld.y - eye.y,
			shadowAnchorDiagnostics.anchorWorld.z - eye.z);
		float2 ndc{};
		// ProjectToNdcUploaded() returns false for a point on or behind the camera.
		if (ProjectToNdcUploaded(lastPerFrame, rel, ndc)) {
			anchorPx = float2((ndc.x * 0.5f + 0.5f) * size.x, (0.5f - ndc.y * 0.5f) * size.y);
			if (anchorPx.x >= 0.0f && anchorPx.x <= size.x && anchorPx.y >= 0.0f && anchorPx.y <= size.y) {
				anchorOnScreen = true;
				cross(anchorPx.x, anchorPx.y, kAnchor, 30.0f);
			}
		}
	}

	// The attached node's own crosses. They belong to the attachment test, so
	// they only exist while an emitter is attached.
	RE::NiPoint3 point{};
	float2 oursPx(0.0f, 0.0f);
	bool ours = false;
	float2 gpuPx(0.0f, 0.0f);
	if (attached) {
		point = attached->attachNode->world.translate;
		if (attached->attachAnchor == static_cast<int>(AttachAnchor::BoundsCentre)) {
			point = attached->attachNode->worldBound.center;
		}

		if (lastPerFrameValid) {
			const float3 eye(lastPerFrame.cameraPosAdjust.x, lastPerFrame.cameraPosAdjust.y, lastPerFrame.cameraPosAdjust.z);
			const float3 rel(point.x - eye.x, point.y - eye.y, point.z - eye.z);
			float2 ndc{};
			if (ProjectToNdcUploaded(lastPerFrame, rel, ndc)) {
				ours = true;
				oursPx = float2((ndc.x * 0.5f + 0.5f) * size.x, (0.5f - ndc.y * 0.5f) * size.y);
				cross(oursPx.x, oursPx.y, kOurs, 42.0f);
			}
		}

		if (lastProbeValid) {
			gpuPx = float2((lastProbeNdc.x * 0.5f + 0.5f) * size.x, (0.5f - lastProbeNdc.y * 0.5f) * size.y);
			cross(gpuPx.x, gpuPx.y, kGpu, 26.0f);
		}
	}

	char lineWorld[256];
	char lineOurs[256];
	char lineGpu[256];
	char lineAnchor[320];
	if (attached) {
		std::snprintf(lineWorld, sizeof(lineWorld), "GPU Particles | %s | node world=(%.2f, %.2f, %.2f)",
			attached->fileName.c_str(), point.x, point.y, point.z);
		if (ours) {
			std::snprintf(lineOurs, sizeof(lineOurs), "CPU yellow = (%.1f, %.1f)", oursPx.x, oursPx.y);
		} else {
			std::snprintf(lineOurs, sizeof(lineOurs), "CPU yellow = n/a");
		}
		if (lastProbeValid) {
			const float dx = gpuPx.x - oursPx.x;
			const float dy = gpuPx.y - oursPx.y;
			std::snprintf(lineGpu, sizeof(lineGpu), "GPU white  = (%.1f, %.1f)   delta=(%+.1f, %+.1f)", gpuPx.x, gpuPx.y, dx, dy);
		} else {
			std::snprintf(lineGpu, sizeof(lineGpu), "GPU white  = n/a (no probe write yet)");
		}
	}

	// The anchor's own line: what it is, where it is, and whether it is on screen
	// at all. A point behind the camera is reported as such instead of being
	// given a made up screen position.
	const char* anchorKind = T(TKEY("shadow_anchor_source_none"), "unbound");
	switch (shadowAnchorDiagnostics.source) {
	case static_cast<int>(ShadowAnchorSource::EyeForward):
		anchorKind = T(TKEY("shadow_anchor_source_eye"), "eye forward");
		break;
	case static_cast<int>(ShadowAnchorSource::EmitterOrigin):
		anchorKind = T(TKEY("shadow_anchor_source_emitter"), "cloud centre");
		break;
	case static_cast<int>(ShadowAnchorSource::EmitterNode):
		anchorKind = T(TKEY("shadow_anchor_source_node"), "node");
		break;
	default:
		break;
	}

	if (shadowAnchorDiagnostics.captured) {
		const char* anchorScreen = T(TKEY("shadow_anchor_overlay_offscreen"), "not on screen");
		char anchorScreenText[64];
		if (anchorOnScreen) {
			std::snprintf(anchorScreenText, sizeof(anchorScreenText), "screen=(%.0f, %.0f)", anchorPx.x, anchorPx.y);
			anchorScreen = anchorScreenText;
		}
		std::snprintf(lineAnchor, sizeof(lineAnchor), "%s | %s%s%s | world=(%.1f, %.1f, %.1f) | %s",
			T(TKEY("shadow_anchor_overlay_title"), "GPU Particles | anchor"),
			anchorKind,
			shadowAnchorDiagnostics.sourceLabel.empty() ? "" : " | ",
			shadowAnchorDiagnostics.sourceLabel.c_str(),
			shadowAnchorDiagnostics.anchorWorld.x, shadowAnchorDiagnostics.anchorWorld.y, shadowAnchorDiagnostics.anchorWorld.z,
			anchorScreen);
	} else {
		lineAnchor[0] = '\0';
	}

	const ImVec2 textPos(18.0f, 18.0f);
	float line = 0.0f;
	if (attached) {
		drawList->AddText(textPos, IM_COL32(255, 255, 255, 255), lineWorld);
		drawList->AddText(ImVec2(textPos.x, textPos.y + 18.0f), kOurs, lineOurs);
		drawList->AddText(ImVec2(textPos.x, textPos.y + 36.0f), kGpu, lineGpu);
		line = 54.0f;
	}
	if (shadowAnchorDiagnostics.captured) {
		drawList->AddText(ImVec2(textPos.x, textPos.y + line), kAnchor, lineAnchor);
		// The name next to the marker as well: the corner line is easy to lose in
		// a busy scene, and the marker's own label is what says what it is.
		if (anchorOnScreen) {
			drawList->AddText(ImVec2(anchorPx.x + 34.0f, anchorPx.y - 8.0f), kAnchor,
				T(TKEY("shadow_anchor_overlay_marker"), "GPU Particles anchor"));
		}
	}

	static double lastLogTime = -1.0e9;
	const double now = ImGui::GetTime();
	if (now - lastLogTime > 1.0) {
		lastLogTime = now;
		if (attached) {
			logger::info("[GPU Particles] OVERLAY {} | {} | {}", lineWorld, lineOurs, lineGpu);
		}
		if (shadowAnchorDiagnostics.captured) {
			logger::info("[GPU Particles] OVERLAY {}", lineAnchor);
		}
	}
}
void GPUParticles::LoadSettings(json& o_json)
{
	InvalidateTransmittance();
	// Validate unsigned Mesh fields before nlohmann conversion (negative integers must not wrap).
	auto effective = o_json;
	const auto limit = [&](const char* name, uint64_t fallback, uint64_t maximum) {
		const auto found = effective.find(name);
		if (found == effective.end()) return;
		bool valid = found->is_number_unsigned() || (found->is_number_integer() && found->get<int64_t>() > 0);
		uint64_t value = valid ? found->get<uint64_t>() : 0;
		if (!valid || !value || value > maximum) { effective[name] = fallback; logger::warn("[GPU Particles] Mesh setting {} invalid; effective={}",name,fallback); }
	};
	const Settings defaults;
	limit("MeshGpuPeakBytes",defaults.MeshGpuPeakBytes,16ull<<30); limit("MeshCpuPeakBytes",defaults.MeshCpuPeakBytes,64ull<<30);
	limit("MeshFileBytes",defaults.MeshFileBytes,UINT32_MAX); limit("MeshTrianglesPerGroup",defaults.MeshTrianglesPerGroup,1ull<<27);
	limit("MeshVertices",defaults.MeshVertices,1ull<<27); limit("MeshTriangles",defaults.MeshTriangles,UINT32_MAX/3);
	limit("MeshMaterials",defaults.MeshMaterials,1024); limit("MeshSubmeshes",defaults.MeshSubmeshes,1024);
	limit("MeshHierarchyDepth",defaults.MeshHierarchyDepth,64); limit("MeshLineBytes",defaults.MeshLineBytes,16ull<<20);
	limit("MeshPolygonWork",defaults.MeshPolygonWork,1000000000000ull);
	if (auto found = effective.find("EnableParticleSceneLighting"); found != effective.end() && !found->is_boolean()) {
		*found = true;
		logger::warn("[GPU Particles] EnableParticleSceneLighting must be a boolean; using true");
	}
	if (auto found = effective.find("MaxParticleSceneLights"); found != effective.end()) {
		if (!found->is_number_unsigned() && !found->is_number_integer()) {
			*found = 64u;
			logger::warn("[GPU Particles] MaxParticleSceneLights must be an integer; using 64");
		} else {
			const int64_t val = found->get<int64_t>();
			*found = static_cast<uint32_t>(std::clamp<int64_t>(val, 0, 256));
		}
	}
	if (auto found = effective.find("SceneProxyTemporalWeight"); found != effective.end()) {
		if (!found->is_number()) {
			*found = 0.75f;
			logger::warn("[GPU Particles] SceneProxyTemporalWeight must be a number; using 0.75");
		} else {
			const float val = found->get<float>();
			*found = std::isfinite(val) ? std::clamp(val, 0.0f, 0.90f) : 0.75f;
		}
	}
	if (auto found = effective.find("EnableScreenSpaceBounce"); found != effective.end() && !found->is_boolean()) {
		*found = false;
		logger::warn("[GPU Particles] EnableScreenSpaceBounce must be a boolean; keeping baseline lighting");
	}
	if (auto found = effective.find("TransparentMotionVectors"); found != effective.end() && !found->is_boolean()) {
		*found = false;
		logger::warn("[GPU Particles] TransparentMotionVectors must be a boolean; using false");
	}
	if (auto found = effective.find("DynamicSurfaceBounceSlots"); found != effective.end()) {
		if (!found->is_number_unsigned() && !found->is_number_integer()) {
			*found = defaults.DynamicSurfaceBounceSlots;
		} else {
			*found = static_cast<uint32_t>(std::clamp<int64_t>(found->get<int64_t>(), 0, 1024));
		}
	}
	if (auto found = effective.find("DynamicCollisionOverflowPolicy"); found != effective.end()) {
		if (!found->is_number_integer()) {
			*found = defaults.DynamicCollisionOverflowPolicy;
		} else {
			*found = static_cast<int>(std::clamp<int64_t>(found->get<int64_t>(), 0, 3));
		}
	}
	const bool previousMotionVectors = settings.TransparentMotionVectors;
	const uint32_t previousBounceSlots = settings.DynamicSurfaceBounceSlots;
	settings = effective;
	if (previousMotionVectors != settings.TransparentMotionVectors) ClearShaderCache();
	if (previousBounceSlots != settings.DynamicSurfaceBounceSlots) particlePoolRebuildPending = true;
	runtimeKernel.SetCollisionOverflowPolicy(
		static_cast<GPUParticlesKernel::CollisionOverflowPolicy>(std::clamp(settings.DynamicCollisionOverflowPolicy, 0, 3)));
	if (meshRuntime) { meshRuntime->committed = false; particlePoolRebuildPending = true; }
	// Attachments live in the settings file, so a settings reload (a profile apply, the remote
	// control, a hand edited file) can change them under definitions that were built earlier.
	// Re-resolving here keeps the two in step; it is a no-op before the emitters exist.
	ApplyAttachments();
}

void GPUParticles::SaveSettings(json& o_json)
{
	o_json = settings;
}

void GPUParticles::RestoreDefaultSettings()
{
	InvalidateTransmittance();
	const bool hadMotionVectors = settings.TransparentMotionVectors;
	const uint32_t previousBounceSlots = settings.DynamicSurfaceBounceSlots;
	settings = {};
	lightProxyDebugMode = 0u;
	if (hadMotionVectors) ClearShaderCache();
	if (previousBounceSlots != settings.DynamicSurfaceBounceSlots) particlePoolRebuildPending = true;
	runtimeKernel.SetCollisionOverflowPolicy(
		static_cast<GPUParticlesKernel::CollisionOverflowPolicy>(std::clamp(settings.DynamicCollisionOverflowPolicy, 0, 3)));
	if (meshRuntime) { meshRuntime->committed = false; particlePoolRebuildPending = true; }
	ApplyAttachments();
}

/**
 * @brief Creates the depth states the occlusion pass picks between.
 * @details Both comparisons are built together, so switching the probe is a pointer swap at
 * draw time instead of a device call inside the draw loop, and the setting that moved is
 * remembered in depthStateFunc so this is a no op on every other frame. Depth writes are off
 * and the stencil is untouched: this pass is tested against the scene's depth, it must not
 * contribute to it - a particle that wrote depth would hide the particles behind it and make
 * everything drawn after this pass measure itself against a depth no geometry produced. See
 * docs/particle-emission-pool.md section 16.3.
 */
void GPUParticles::EnsureDepthStates()
{
	const int requestedFunc = std::clamp(settings.DepthFuncMode, 0, 1);
	if (depthStateFunc == requestedFunc && occludeDepthStates[0] && occludeDepthStates[1] && noDepthTestState)
		return;

	auto* device = globals::d3d::device;
	if (!device)
		return;

	if (!noDepthTestState) {
		// The explicit opt out state; see GPUParticles::noDepthTestState for why the default
		// state a null pointer stands for cannot be used here.
		D3D11_DEPTH_STENCIL_DESC offDesc{};
		offDesc.DepthEnable = FALSE;
		offDesc.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO;
		offDesc.StencilEnable = FALSE;
		DX::ThrowIfFailed(device->CreateDepthStencilState(&offDesc, noDepthTestState.put()));
	}

	// Index i is the comparison DepthFunc(i) names, which is what lets Draw() select the state
	// with the clamped setting directly.
	const D3D11_COMPARISON_FUNC comparisons[] = { D3D11_COMPARISON_LESS_EQUAL, D3D11_COMPARISON_GREATER_EQUAL };

	D3D11_DEPTH_STENCIL_DESC depthDesc{};
	depthDesc.DepthEnable = TRUE;
	depthDesc.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO;
	depthDesc.StencilEnable = FALSE;

	for (size_t i = 0; i < 2; ++i) {
		depthDesc.DepthFunc = comparisons[i];
		DX::ThrowIfFailed(device->CreateDepthStencilState(&depthDesc, occludeDepthStates[i].put()));
	}

	depthStateFunc = requestedFunc;
	logger::info("[GPU Particles] Occlusion depth states built (comparison {})",
		requestedFunc == static_cast<int>(DepthFunc::LessEqual) ? "LessEqual" : "GreaterEqual");
}

void GPUParticles::SetupResources()
{
	nativeBirthVelocityBuffer.reset();
	nativeBirthVelocityAttempted = false;
	sceneMotionBlends = {};
	ResetTransmittance();
	physicalInputs = {}; physicalMaterialBuffer = nullptr; physicalMaterialCapacity = 0;
	physicalMaterialScratch.clear();
	volumeRenderer = {};
	shaderCacheClearRequested.exchange(false, std::memory_order_acq_rel);
	ApplyShaderCacheClear();
	pointLighting = {};
	lightProxy.Reset();
	instanceLocalAtlasSlotPlusOne.clear();
	frameLocalAtlasSlots.clear();
	sceneLightInject = {};
	logger::info("[GPU Particles] SetupResources begin");
	CreateParticleBuffer();
	// The sort buffers follow the particle buffer: they are sized by the biggest
	// render group, which the emitters themselves define. On startup this runs before
	// DataLoaded has parsed them, so there is nothing to size yet and Draw() builds
	// them on the first frame that has emitters (docs/design/depth-sorting.md).
	CreateSortResources();
	// The per emitter render data is a device object like the rest of them, so it is
	// dropped here and rebuilt by the first frame that needs it. A device reset
	// invalidates the old buffer.
	emitterRenderDataBuffer = nullptr;
	renderDataCapacity = 0;
	emitterRenderDataScratch.clear();
	slabMetaBuffer = nullptr;
	slabMetaCapacity = 0;
	slabMetaScratch.clear();
	sortWorkSpanBuffer = nullptr;
	sortWorkSpanCapacity = 0;
	// Frustum culling is disabled again (2026-10-18, docs/design/culling-indirect.md
	// section 20.16): the engine / CS already culls off screen particles, so this pass
	// bought nothing and its profiler interaction is unexplained. Restore as a block.
//	try {
//		CreateCullingResources();
//	} catch (const std::exception& e) {
//		logger::error("[GPU Particles] Culling resources failed ({}); drawing every slot instead", e.what());
//		visibleListBuffer = nullptr;
//		indirectArgsBuffer = nullptr;
//		countBuffer = nullptr;
//		countStagingBuffer = nullptr;
//	}
	CreateShaders();

	emitterCB = eastl::make_unique<ConstantBuffer>(ConstantBufferDesc<EmitterData>(), "GPUParticles::EmitterCB");
	perFrameCB = eastl::make_unique<ConstantBuffer>(ConstantBufferDesc<PerFrameData>(), "GPUParticles::PerFrameCB");
	sortBatchedCB = eastl::make_unique<ConstantBuffer>(ConstantBufferDesc<SortBatchedCBData>(), "GPUParticles::SortBatchedCB");

	// The fixed world anchor probe (see ShadowAnchorDiagnostics). Three resources
	// and a constant buffer:
	//
	//   anchorProbeBuffer   the payload the probe's pixel shader writes through a
	//                       UAV; DEFAULT usage, because the GPU writes it and a
	//                       DEFAULT buffer is the one that can be copied OUT of
	//   anchorProbeStaging  the mirror the numbers are read back through
	//   anchorProbeTarget   the one pixel render target the probe draws into
	//   anchorProbeCB       the captured anchor
	//
	// None of them is created per frame: a frame never allocates a resource
	// (the note in Reset()).
	{
		D3D11_BUFFER_DESC anchorDesc{};
		anchorDesc.Usage = D3D11_USAGE_DEFAULT;
		anchorDesc.BindFlags = D3D11_BIND_UNORDERED_ACCESS;
		anchorDesc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
		anchorDesc.StructureByteStride = sizeof(float4);
		anchorDesc.ByteWidth = static_cast<UINT>(sizeof(float4) * kAnchorProbeWords);
		anchorProbeBuffer = eastl::make_unique<Buffer>(anchorDesc, nullptr, "GPUParticles::AnchorProbe");

		D3D11_UNORDERED_ACCESS_VIEW_DESC anchorUavDesc{};
		anchorUavDesc.Format = DXGI_FORMAT_UNKNOWN;
		anchorUavDesc.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
		anchorUavDesc.Buffer.FirstElement = 0;
		anchorUavDesc.Buffer.NumElements = kAnchorProbeWords;
		anchorUavDesc.Buffer.Flags = 0;
		anchorProbeBuffer->CreateUAV(anchorUavDesc);

		D3D11_BUFFER_DESC anchorStagingDesc{};
		anchorStagingDesc.Usage = D3D11_USAGE_STAGING;
		anchorStagingDesc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
		anchorStagingDesc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
		anchorStagingDesc.StructureByteStride = sizeof(float4);
		anchorStagingDesc.ByteWidth = anchorDesc.ByteWidth;
		anchorProbeStaging = eastl::make_unique<Buffer>(anchorStagingDesc, nullptr, "GPUParticles::AnchorProbeStaging");

		D3D11_TEXTURE2D_DESC anchorTargetDesc{};
		anchorTargetDesc.Width = 1;
		anchorTargetDesc.Height = 1;
		anchorTargetDesc.MipLevels = 1;
		anchorTargetDesc.ArraySize = 1;
		anchorTargetDesc.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
		anchorTargetDesc.SampleDesc.Count = 1;
		anchorTargetDesc.Usage = D3D11_USAGE_DEFAULT;
		anchorTargetDesc.BindFlags = D3D11_BIND_RENDER_TARGET;
		anchorProbeTarget = eastl::make_unique<Texture2D>(anchorTargetDesc, "GPUParticles::AnchorProbeTarget");
		D3D11_RENDER_TARGET_VIEW_DESC anchorRtvDesc{};
		anchorRtvDesc.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
		anchorRtvDesc.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;
		anchorProbeTarget->CreateRTV(anchorRtvDesc);

		anchorProbeCB = eastl::make_unique<ConstantBuffer>(ConstantBufferDesc<float4>(), "GPUParticles::AnchorProbeCB");
	}

	// Additive blending is order independent, which is what lets this first version
	// skip sorting the particles back to front. Alpha blending would need a GPU
	// sort before it could composite correctly.
	D3D11_BLEND_DESC blendDesc{};
	blendDesc.RenderTarget[0].BlendEnable = TRUE;
	blendDesc.RenderTarget[0].SrcBlend = D3D11_BLEND_ONE;
	blendDesc.RenderTarget[0].DestBlend = D3D11_BLEND_ONE;
	blendDesc.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
	blendDesc.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ZERO;
	blendDesc.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_ONE;
	blendDesc.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
	blendDesc.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
	DX::ThrowIfFailed(globals::d3d::device->CreateBlendState(&blendDesc, additiveBlendState.put()));

	// The alpha counterpart: ONE / INV_SRC_ALPHA, with the sprite premultiplied by
	// RenderPS.hlsl. It blends with the sprite's alpha, so it needs the particles back to
	// front - which the depth sort provides. Only the colour blend changes: the alpha
	// blend terms stay as they are above, because this pass has no business perturbing
	// the alpha the rest of the frame accumulates.
	//
	// All Alpha spellings use this state with the same premultiplied material output
	// as Additive. Only the destination factor distinguishes these two operations.
	blendDesc.RenderTarget[0].DestBlend = D3D11_BLEND_INV_SRC_ALPHA;
	DX::ThrowIfFailed(globals::d3d::device->CreateBlendState(&blendDesc, premultipliedBlendState.put()));



	// The sprite sampler RenderPS.hlsl reads at s1: MIN_MAG_MIP_LINEAR with clamped
	// addressing. The shader cannot carry the state itself, so it is built here with
	// the rest of the device state and bound by Draw() for the particle pass
	// (docs/issues/texture-array.md).
	//
	// The description itself is NOT written out here: the same sampler reads the
	// variance shadow map, whose two cascades live in two mip levels, and the
	// production reads them with SampleLevel(.., 1u - cascadeIndex). The state
	// therefore has to be able to address every mip, which is a property of the
	// description and not of this call site - so the description lives in one
	// place, and the offline regression probe builds the very same state from it
	// (tools/gpuparticles-regression/shadow_sampler_probe.cpp,
	// docs/issues/shadow-sampling.md).
	D3D11_SAMPLER_DESC samplerDesc = Util::MakeLinearClampSamplerDesc();
	DX::ThrowIfFailed(globals::d3d::device->CreateSamplerState(&samplerDesc, linearClampSampler.put()));
	Util::SetResourceName(linearClampSampler.get(), "GPUParticles::LinearClampSampler");

	// The depth states the occlusion pass binds are device state like the two blend states
	// above, so they belong here as well. Building them is idempotent and records which
	// comparison they were built with; Draw() calls the same helper again if the panel's
	// comparison probe moved.
	EnsureDepthStates();

	// On startup this runs before DataLoaded has parsed the emitters and does
	// nothing. After a device reset the emitters are already known, but the SRVs and
	// point cloud buffers belonged to the previous device, so both caches are rebuilt
	// here without re-reading the INIs (which would also reset every emitter's runtime
	// emission state for no reason).
	if (!emitters.empty()) {
		ClearEmitterTextures();
		ClearPointClouds();
		LoadEmitterTextures();
		LoadMaterialTextures();
		LoadPointClouds();
	}
	logger::info("[GPU Particles] SetupResources done");
}

void GPUParticles::Reset()
{
	// Present observes pause/suspension even when neither particle update entry ran.
	const bool paused = globals::game::ui && globals::game::ui->GameIsPaused();
	if (paused || !settings.Enabled || (globals::state && globals::state->IsMainOrLoadingMenuOpen()))
		GPUParticlesNativeInputs::Inputs::Get().Invalidate();
	if (nativeContact) ObserveNativeContactPause(paused);
	transmittanceConsumer.Invalidate(globals::d3d::context);
	// Present releases only CPU publications/borrowed producer references. Persistent
	// buffers/stages are prepared transactionally; resolution-dependent native depth
	// is matched before geometry and retired by EVENT, never rebuilt on every Reset.
	if (meshRuntime) {
		meshRuntime->worldDepthCamera.EndFrame();
		if (meshRuntime->surface) meshRuntime->surface->EndFrame();
	}
	RetireMeshSunShadowDiagnostics();
}

void GPUParticles::ClearShaderCache()
{
	// The file watcher can ask from another thread while a row upload is in progress.
	shaderCacheClearRequested.store(true, std::memory_order_release);
}

void GPUParticles::ApplyShaderCacheClear()
{
	meshSunShadow.reset();
	if (nativeContact) {
		InvalidateNativeContact(true);
		nativeContact->attempted = false;
		nativeContact->publishShaders = {};
	}
	if (meshRuntime) {
		meshRuntime->committed = false;
		if (meshRuntime->states) meshRuntime->states->Invalidate("shader invalidation requires matched main pool");
		particlePoolRebuildPending = true;
	}
	// Shader identity alone does not change the particle/auxiliary resources or frozen pose.
	const bool preserveCrossSnapshot = !particlePoolRebuildPending && CrossReady();
	frameLifecycle.Invalidate();
	InvalidateRibbon(true);
	if (preserveCrossSnapshot)
		crossSnapshotGeneration = frameLifecycle.Generation();
	else
		crossSnapshotValid = false;
	InvalidateTransmittance();
	volumeRenderer.ClearShaders();
	ClearTransmittanceShaders();
	shaderCompilationAttempted = false;
	updateShaderCompilationAttempted = false;
	lightProxy.ClearShaders();
	screenSpaceBounce = {};
	sceneLightInject.shader = nullptr;
	sceneLightInject.compilationAttempted = false;
	// Only drop the compiled shaders here. Draw() recompiles them lazily on the next
	// frame that actually needs them, which matches how the other features treat
	// their shader cache and keeps the caller (disk cache clearing, file watcher)
	// from paying for five HLSL compiles inline.
	crossEmitCS = nullptr;
	crossSimulateCS = nullptr;
	emitBatchedCrossCS = nullptr;
	simulateBatchedCrossCS = nullptr;
	crossRenderVS = nullptr;
	crossRenderVSSorted = nullptr;
	crossShaderCompilationAttempted = false;
	if (!crossAvailable && std::any_of(emitters.begin(), emitters.end(), [](const auto& definition) {
		return definition.renderMode == RenderMode::CrossBillboard && definition.quota != 0;
	})) {
		particlePoolRebuildPending = true;
		logger::info("[GPU Particles] Cross recovery requests matching main/aux pool rebuild; existing particles will reset");
	}
	renderVS = nullptr;
	renderVSCulled = nullptr;
	renderVSSorted = nullptr;
	renderPS = nullptr;
	renderPSProbe = nullptr;
	simulateCS = nullptr;
	emitCS = nullptr;
	cullCS = nullptr;
	sortBuildCS = nullptr;
	sortBuildBatchedCS = nullptr;
	sortHistogramCS = nullptr;
	sortScanCS = nullptr;
	sortScatterCS = nullptr;
	anchorProbeVS = nullptr;
	anchorProbePS = nullptr;
	meshEmission.Reset();
	meshSceneCapture.Reset();
}

void GPUParticles::SyncSceneMeshEmissionTargets()
{
	if (!loaded || !settings.Enabled)
		return;
	meshSceneCapture.SyncTargets(emitters, settings.FollowPlayer && !sourceOverride);
}

void GPUParticles::BeginSceneMeshCaptureWindow(bool a_firstPerson)
{
	meshSceneCapture.BeginWindow(a_firstPerson);
}

void GPUParticles::EndSceneMeshCaptureWindow()
{
	meshSceneCapture.EndWindow();
}

void GPUParticles::OnSceneMeshSetupGeometry(const RE::BSShader* a_shader, RE::BSRenderPass* a_pass)
{
	meshSceneCapture.OnSetupGeometry(a_shader, a_pass);
}

void GPUParticles::ClearPendingSceneMeshCapture()
{
	meshSceneCapture.ClearPending();
}

void GPUParticles::OnSceneMeshDrawIndexed(ID3D11DeviceContext* a_context, void (*a_origDraw)(ID3D11DeviceContext*, UINT, UINT, INT), UINT a_count, UINT a_start, INT a_base)
{
	meshSceneCapture.OnDrawIndexed(a_context, meshEmission, a_origDraw, a_count, a_start, a_base);
}

namespace
{
	class GPUParticlesMenuEventHandler final : public RE::BSTEventSink<RE::MenuOpenCloseEvent>
	{
	public:
		static void Register()
		{
			static GPUParticlesMenuEventHandler singleton;
			static bool registered = false;
			if (registered)
				return;
			if (auto* ui = globals::game::ui) {
				ui->GetEventSource<RE::MenuOpenCloseEvent>()->AddEventSink(&singleton);
				registered = true;
			}
		}

		RE::BSEventNotifyControl ProcessEvent(const RE::MenuOpenCloseEvent* a_event, RE::BSTEventSource<RE::MenuOpenCloseEvent>*) override
		{
			if (a_event && a_event->opening && a_event->menuName == RE::MainMenu::MENU_NAME) {
				globals::features::gpuParticles.OnMainMenuOpened();
			}
			return RE::BSEventNotifyControl::kContinue;
		}
	};
}

void GPUParticles::DataLoaded()
{
	GPUParticlesMenuEventHandler::Register();
	(void)GPUParticlesNativeInputs::Inputs::Get().Install();
	meshDataLoaded = true;
	LoadEmitters(true);
}

#include "GPUParticlesCrossRuntime.h"
#include "GPUParticlesReloadTrace.h"
#include "GPUParticlesRibbonRuntime.h"
#include "GPUParticlesRibbonRender.h"
#include "GPUParticlesMeshIntegration.h"
#include "GPUParticlesMeshSurfaceRuntime.h"
#include "GPUParticlesSunShadowRuntime.h"
#include "GPUParticlesContactRuntime.h"
#include "GPUParticlesScreenSpaceBounce.h"
#include "GPUParticlesControlPlane.h"
#include "GPUParticlesBinderRuntime.h"

void GPUParticles::CreateParticleBuffer()
{
	if (meshMainGeneration == UINT64_MAX) throw std::overflow_error("Mesh main generation exhausted");
	++meshMainGeneration;
	if (meshRuntime && meshRuntime->states) { meshRuntime->states->Invalidate("main pool rebuilt"); meshRuntime->committed = false; }
	InvalidateRibbon(true);
	crossAvailable = false;
	crossSnapshotValid = false;
	crossStateBuffer = nullptr;
	crossEmitterBuffer = nullptr;
	frameLifecycle.Invalidate();
	InvalidateTransmittance();
	// Creation replaces members incrementally. A failure must never admit a partial
	// pool to Draw(), including when resource setup rather than reload requested it.
	particlePoolRebuildPending = true;
	// The probe readings describe slots of the buffer that is about to be replaced, so
	// they go with it (docs/issues/performance.md).
	InvalidateParticleProbes();

	// Read once per recreation so the buffers and their views agree on the size, and
	// so a settings or emitter change cannot leave them out of step part way through
	// the function.
	const uint32_t staticSlots = ComputeStaticTotalSlots();
	const uint32_t dynBlocks = ComputeDynamicSuperblocks(staticSlots);
	const uint32_t totalSlots = staticSlots + dynBlocks * GPUParticlesKernel::TwoLevelSlabAllocator::kSuperblockSlots;
	tier1ContactSlots = (dynBlocks > 0 && GPUParticlesContact::NativeContactSupported())
		? std::clamp(settings.DynamicSurfaceBounceSlots, 0u, 1024u)
		: 0u;
	if (TotalContactSlots() == 0) RetireNativeContact();
	// One freelist head per emitter, plus dynamic instance heads.
	const uint32_t staticEmitterCount = std::max<uint32_t>(1u, static_cast<uint32_t>(emitters.size()));
	const uint32_t emitterCount = staticEmitterCount + (dynBlocks > 0 ? kMaxDynamicInstances : 0u);

	if (totalSlots == 0) {
		// Nothing to simulate: the emitter list is empty, or every emitter was
		// truncated to nothing. Dropping the buffers keeps Draw() from dispatching
		// into a zero sized UAV.
		particleBuffer = nullptr;
		deadListBuffer = nullptr;
		deadCountBuffer = nullptr;
		deadCountStaging = nullptr;
		deadCountStagingCapacity = 0;
		particleProbeStaging = nullptr;
		bufferCapacity = 0;
		bufferEmitterCount = static_cast<uint32_t>(emitters.size());
		dynamicSlotBase = 0;
		dynamicSuperblocks = 0;
		dynamicDeadCountBase = emitterCount;
		tier1ContactSlots = 0;
		runtimeKernel.ConfigurePool(dynamicSlotBase, dynamicSuperblocks, dynamicDeadCountBase);
		runtimeKernel.ConfigureContactPool(0u,
			static_cast<GPUParticlesKernel::CollisionOverflowPolicy>(std::clamp(settings.DynamicCollisionOverflowPolicy, 0, 3)));
		CreateCrossResources(); // Also releases all optional Cross objects when C=0.
		particlePoolRebuildPending = false;
		return;
	}

	D3D11_BUFFER_DESC bufferDesc{};
	bufferDesc.Usage = D3D11_USAGE_DEFAULT;
	bufferDesc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
	bufferDesc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
	bufferDesc.StructureByteStride = sizeof(ParticleData);
	bufferDesc.ByteWidth = static_cast<UINT>(sizeof(ParticleData) * totalSlots);

	// D3D11 leaves a freshly created buffer uninitialised and the simulation reads
	// maxLife == 0 as "this slot is not alive". Seeding the buffer with zeroes
	// therefore keeps the first frame from integrating garbage positions.
	eastl::vector<ParticleData> initialState(totalSlots);
	memset(initialState.data(), 0, sizeof(ParticleData) * totalSlots);

	D3D11_SUBRESOURCE_DATA initialData{};
	initialData.pSysMem = initialState.data();

	particleBuffer = eastl::make_unique<Buffer>(bufferDesc, &initialData, "GPUParticles::Particles");

	D3D11_SHADER_RESOURCE_VIEW_DESC srvDesc{};
	srvDesc.Format = DXGI_FORMAT_UNKNOWN;
	srvDesc.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
	srvDesc.Buffer.FirstElement = 0;
	srvDesc.Buffer.NumElements = totalSlots;
	particleBuffer->CreateSRV(srvDesc);

	D3D11_UNORDERED_ACCESS_VIEW_DESC uavDesc{};
	uavDesc.Format = DXGI_FORMAT_UNKNOWN;
	uavDesc.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
	uavDesc.Buffer.FirstElement = 0;
	uavDesc.Buffer.NumElements = totalSlots;
	// No D3D11_BUFFER_UAV_FLAG_APPEND: the emission and simulation passes exchange
	// slots through the freelist below with explicit InterlockedAdd indices, which
	// append/consume counters would not leave them free to do.
	uavDesc.Buffer.Flags = 0;
	particleBuffer->CreateUAV(uavDesc);

	// Freelist. Its regions line up with the slot ranges exactly, so a single buffer
	// covers every emitter: emitter i owns [slotBase_i, slotBase_i + quota_i) and the
	// entries hold local indices, which is why EmitCS.hlsl turns an entry back into a
	// pool slot through slotBase + entry. Seeding region i with 0..quota_i-1 therefore
	// starts every slot of every emitter out free. (Writing the global slot instead
	// would work for a single emitter but lets later emitters overwrite the slots of
	// earlier ones - see docs/particle-emission-pool.md section 12.2.)
	eastl::vector<uint32_t> initialDeadList(totalSlots);
	for (const auto& emitter : emitters) {
		for (uint32_t local = 0; local < emitter.quota; local++)
			initialDeadList[emitter.slotBase + local] = local;
	}

	D3D11_SUBRESOURCE_DATA deadListData{};
	deadListData.pSysMem = initialDeadList.data();

	// Hand-filled descriptor: Buffer.h's StructuredBufferDesc(UINT, bool) overload is
	// built for CPU writable, SRV only dynamic buffers and cannot produce a UAV, see
	// the note in CreateCullingResources(). Same shape as the particle buffer above.
	D3D11_BUFFER_DESC deadListDesc{};
	deadListDesc.Usage = D3D11_USAGE_DEFAULT;
	deadListDesc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
	deadListDesc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
	deadListDesc.StructureByteStride = sizeof(uint32_t);
	deadListDesc.ByteWidth = static_cast<UINT>(sizeof(uint32_t) * totalSlots);
	deadListBuffer = eastl::make_unique<Buffer>(deadListDesc, &deadListData, "GPUParticles::DeadList");

	D3D11_UNORDERED_ACCESS_VIEW_DESC deadListUavDesc{};
	deadListUavDesc.Format = DXGI_FORMAT_UNKNOWN;
	deadListUavDesc.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
	deadListUavDesc.Buffer.FirstElement = 0;
	deadListUavDesc.Buffer.NumElements = totalSlots;
	deadListUavDesc.Buffer.Flags = 0;
	deadListBuffer->CreateUAV(deadListUavDesc);

	// Stack pointers into the freelist, one per emitter: head_i == quota_i means every
	// slot of that emitter is still free, so every emitter start out full.
	eastl::vector<uint32_t> initialDeadCount(emitterCount, 0);
	for (size_t i = 0; i < emitters.size(); i++)
		initialDeadCount[i] = emitters[i].quota;
	for (uint32_t slot = 0; slot < totalSlots - staticSlots; ++slot)
		initialDeadList[staticSlots + slot] = slot & (GPUParticlesKernel::TwoLevelSlabAllocator::kSuperblockSlots - 1u);

	D3D11_SUBRESOURCE_DATA deadCountData{};
	deadCountData.pSysMem = initialDeadCount.data();

	D3D11_BUFFER_DESC deadCountDesc{};
	deadCountDesc.Usage = D3D11_USAGE_DEFAULT;
	deadCountDesc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
	deadCountDesc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
	deadCountDesc.StructureByteStride = sizeof(uint32_t);
	deadCountDesc.ByteWidth = static_cast<UINT>(sizeof(uint32_t) * emitterCount);
	deadCountBuffer = eastl::make_unique<Buffer>(deadCountDesc, &deadCountData, "GPUParticles::DeadCount");

	D3D11_UNORDERED_ACCESS_VIEW_DESC deadCountUavDesc{};
	deadCountUavDesc.Format = DXGI_FORMAT_UNKNOWN;
	deadCountUavDesc.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
	deadCountUavDesc.Buffer.FirstElement = 0;
	deadCountUavDesc.Buffer.NumElements = emitterCount;
	deadCountUavDesc.Buffer.Flags = 0;
	deadCountBuffer->CreateUAV(deadCountUavDesc);

	// Staging mirror of deadCountBuffer, which is where the settings panel's live counts
	// come from (see Draw()). It is created here with the buffers it mirrors rather than on
	// demand, so no frame ever allocates a resource (the Reset() note explains why that
	// matters); at 4 bytes per emitter it costs nothing to keep around. deadCountBuffer
	// binds no shader resource view, so CopyResource only needs the two to match in size,
	// format and dimension - which they do, both being structured uint32 arrays of
	// emitterCount elements.
	D3D11_BUFFER_DESC deadCountStagingDesc{};
	deadCountStagingDesc.Usage = D3D11_USAGE_STAGING;
	deadCountStagingDesc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
	deadCountStagingDesc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
	deadCountStagingDesc.StructureByteStride = sizeof(uint32_t);
	deadCountStagingDesc.ByteWidth = static_cast<UINT>(sizeof(uint32_t) * emitterCount);
	deadCountStaging = eastl::make_unique<Buffer>(deadCountStagingDesc, nullptr, "GPUParticles::DeadCountStaging");
	deadCountStagingCapacity = emitterCount;

	// Staging mirror the settings panel's ParticlePos readout is copied through. kProbeSlots
	// slots rather than the whole pool: the readout needs one representative live particle per
	// emitter, and Draw() copies that emitter's newest slots into here with a box copy, so the
	// mirror never grows past 1.5 KB. Same reason as deadCountStaging for creating it here -
	// a frame must never allocate a resource (see the Reset() note) - and it is only filled
	// while the panel is open, because the copy plus the Map stalls the pipeline.
	D3D11_BUFFER_DESC probeStagingDesc{};
	probeStagingDesc.Usage = D3D11_USAGE_STAGING;
	probeStagingDesc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
	probeStagingDesc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
	probeStagingDesc.StructureByteStride = sizeof(ParticleData);
	probeStagingDesc.ByteWidth = static_cast<UINT>(sizeof(ParticleData) * kProbeSlots);
	particleProbeStaging = eastl::make_unique<Buffer>(probeStagingDesc, nullptr, "GPUParticles::ParticleProbeStaging");

	// Clip probe (see kClipProbeWords). Two independent byte address buffers: the payload RenderPS.hlsl
	// publishes with one 128 bit atomic exchange per fragment, and the flag that says a fragment ran at
	// all. They are separate resources on purpose - Buffer owns a single UAV per object, so two views
	// over one resource would overwrite each other. Buffer does NOT create its views on construction,
	// and leaving that out fails silently: the buffer exists, its resource pointer is non-null, and
	// only the view stays null.
	{
		D3D11_BUFFER_DESC clipProbeDesc{};
		clipProbeDesc.Usage = D3D11_USAGE_DEFAULT;
		clipProbeDesc.BindFlags = D3D11_BIND_UNORDERED_ACCESS;
		clipProbeDesc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
		clipProbeDesc.StructureByteStride = sizeof(uint32_t);
		clipProbeDesc.ByteWidth = static_cast<UINT>(sizeof(uint32_t) * kClipProbeWords);
		clipProbeBuffer = eastl::make_unique<Buffer>(clipProbeDesc, nullptr, "GPUParticles::ClipProbe");

		D3D11_UNORDERED_ACCESS_VIEW_DESC clipProbeUavDesc{};
		clipProbeUavDesc.Format = DXGI_FORMAT_UNKNOWN;
		clipProbeUavDesc.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
		clipProbeUavDesc.Buffer.FirstElement = 0;
		clipProbeUavDesc.Buffer.NumElements = kClipProbeWords;
		clipProbeUavDesc.Buffer.Flags = 0;
		clipProbeBuffer->CreateUAV(clipProbeUavDesc);

		D3D11_BUFFER_DESC clipProbeFlagDesc = clipProbeDesc;
		clipProbeFlagDesc.ByteWidth = static_cast<UINT>(sizeof(uint32_t) * kClipProbeFlagWords);
		clipProbeFlagBuffer = eastl::make_unique<Buffer>(clipProbeFlagDesc, nullptr, "GPUParticles::ClipProbeFlag");
		clipProbeUavDesc.Buffer.NumElements = kClipProbeFlagWords;
		clipProbeFlagBuffer->CreateUAV(clipProbeUavDesc);

		D3D11_BUFFER_DESC clipProbeStagingDesc{};
		clipProbeStagingDesc.Usage = D3D11_USAGE_STAGING;
		clipProbeStagingDesc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
		clipProbeStagingDesc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
		clipProbeStagingDesc.StructureByteStride = sizeof(uint32_t);
		clipProbeStagingDesc.ByteWidth = clipProbeDesc.ByteWidth;
		clipProbeStaging = eastl::make_unique<Buffer>(clipProbeStagingDesc, nullptr, "GPUParticles::ClipProbeStaging");

		clipProbeStagingDesc.ByteWidth = clipProbeFlagDesc.ByteWidth;
		clipProbeFlagStaging = eastl::make_unique<Buffer>(clipProbeStagingDesc, nullptr, "GPUParticles::ClipProbeFlagStaging");
	}

	// Only record the sizes once the buffers and their views exist, so a failed creation
	// leaves the previous sizes in place and Draw() retries the rebuild on the next frame.
	bufferCapacity = totalSlots;
	// The freelist head buffer has one entry per emitter, so its size is tracked
	// separately from the slot count: an emitter added without the total changing still
	// needs a head of its own.
	bufferEmitterCount = static_cast<uint32_t>(emitters.size());
	dynamicSlotBase = staticSlots;
	dynamicSuperblocks = dynBlocks;
	dynamicDeadCountBase = staticEmitterCount;
	runtimeKernel.ConfigurePool(dynamicSlotBase, dynamicSuperblocks, dynamicDeadCountBase);
	runtimeKernel.ConfigureContactPool(tier1ContactSlots,
		static_cast<GPUParticlesKernel::CollisionOverflowPolicy>(std::clamp(settings.DynamicCollisionOverflowPolicy, 0, 3)));
	ValidateContactBindingFeasibility();
	CreateCrossResources();
	if (meshRuntime && meshRuntime->mainAdditionalBytes) {
		meshRuntime->matchedMain[0].copy_from(particleBuffer->resource.get());
		meshRuntime->matchedMain[1].copy_from(deadListBuffer->resource.get());
		meshRuntime->matchedMain[2].copy_from(deadCountBuffer->resource.get());
		meshRuntime->matchedMain[3].copy_from(deadCountStaging->resource.get());
	}
	particlePoolRebuildPending = false;
}

void GPUParticles::CreateSortResources()
{
	// The sort runs on one render group at a time, so its buffers have to be as
	// large as the biggest group - not as large as the pool. A group holds the
	// particles and Ribbon segments of all Alpha emitters with the same effective
	// depth state, so an individual emitter's quota is not a safe capacity bound.
	uint32_t maxEntries = 0;
	for (const auto& group : renderGroups)
		maxEntries = std::max(maxEntries, group.totalEntries);

	if (maxEntries == 0) {
		sortSlotBuffer = nullptr;
		sortKeyBuffer = nullptr;
		sortSortedSlotBuffer = nullptr;
		sortBinBuffer = nullptr;
		sortRankBuffer = nullptr;
		sortCapacity = 0;
		return;
	}

	const uint32_t allocEntries = std::min(kMaxSortPrimitives, std::max(maxEntries, std::max(4096u, sortCapacity * 2u)));

	// The three list buffers: the slots, their distance keys, and the sorted list.
	// All three are uint arrays of the group's length.
	D3D11_BUFFER_DESC listDesc{};
	listDesc.Usage = D3D11_USAGE_DEFAULT;
	listDesc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
	listDesc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
	listDesc.StructureByteStride = sizeof(uint32_t);
	listDesc.ByteWidth = static_cast<UINT>(sizeof(uint32_t) * allocEntries);

	// The buffers are built into locals and only handed over at the very end.
	// A creation that fails halfway through (the views are the part that can
	// fail) would otherwise leave the members in a half built state, and the
	// next frame would use a buffer whose views are missing - which looks like
	// a sort that produced no order at all. This way a failure leaves the
	// previous buffers alone, and SortResourcesUsable() is what keeps a
	// previous buffer that is too small from being used.
	auto slots = eastl::make_unique<Buffer>(listDesc, nullptr, "GPUParticles::SortSlots");
	auto keys = eastl::make_unique<Buffer>(listDesc, nullptr, "GPUParticles::SortKeys");
	auto sorted = eastl::make_unique<Buffer>(listDesc, nullptr, "GPUParticles::SortSortedSlots");

	// Every one of them is written by one pass and read by another, so each needs a
	// shader resource view and an unordered access view. They are never bound in both
	// roles at the same time: the build pass writes the first two while the particle
	// buffer is the only thing read, and the scatter pass reads them while it writes
	// the third.
	D3D11_SHADER_RESOURCE_VIEW_DESC listSrvDesc{};
	listSrvDesc.Format = DXGI_FORMAT_UNKNOWN;
	listSrvDesc.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
	listSrvDesc.Buffer.FirstElement = 0;
	listSrvDesc.Buffer.NumElements = allocEntries;

	D3D11_UNORDERED_ACCESS_VIEW_DESC listUavDesc{};
	listUavDesc.Format = DXGI_FORMAT_UNKNOWN;
	listUavDesc.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
	listUavDesc.Buffer.FirstElement = 0;
	listUavDesc.Buffer.NumElements = allocEntries;
	listUavDesc.Buffer.Flags = 0;

	for (auto* buffer : { slots.get(), keys.get(), sorted.get() }) {
		buffer->CreateSRV(listSrvDesc);
		buffer->CreateUAV(listUavDesc);
	}

	// The two bin sized buffers: the histogram (rewritten in place into the base
	// offsets by the scan pass) and the per bin counters of the scatter pass. They are
	// fixed size, because the number of bins is a property of the sort and not of the
	// content: 32768 entries is 128 KB each.
	D3D11_BUFFER_DESC binDesc{};
	binDesc.Usage = D3D11_USAGE_DEFAULT;
	binDesc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
	binDesc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
	binDesc.StructureByteStride = sizeof(uint32_t);
	binDesc.ByteWidth = static_cast<UINT>(sizeof(uint32_t) * kSortBinCount);

	eastl::unique_ptr<Buffer> bins, ranks;
	const bool keepBins = GPUParticlesMesh::Integration::FixedSortBuffersReusable(globals::d3d::device,sortBinBuffer.get(),sortRankBuffer.get(),kSortBinCount);
	if(!keepBins){bins=eastl::make_unique<Buffer>(binDesc,nullptr,"GPUParticles::SortBins");ranks=eastl::make_unique<Buffer>(binDesc,nullptr,"GPUParticles::SortRank");}

	D3D11_SHADER_RESOURCE_VIEW_DESC binSrvDesc{};
	binSrvDesc.Format = DXGI_FORMAT_UNKNOWN;
	binSrvDesc.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
	binSrvDesc.Buffer.FirstElement = 0;
	binSrvDesc.Buffer.NumElements = kSortBinCount;

	D3D11_UNORDERED_ACCESS_VIEW_DESC binUavDesc{};
	binUavDesc.Format = DXGI_FORMAT_UNKNOWN;
	binUavDesc.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
	binUavDesc.Buffer.FirstElement = 0;
	binUavDesc.Buffer.NumElements = kSortBinCount;
	binUavDesc.Buffer.Flags = 0;

	if(!keepBins){bins->CreateSRV(binSrvDesc);bins->CreateUAV(binUavDesc);ranks->CreateUAV(binUavDesc);}

	// Everything is there: the members change now.
	sortSlotBuffer = std::move(slots);
	sortKeyBuffer = std::move(keys);
	sortSortedSlotBuffer = std::move(sorted);
	if(!keepBins){sortBinBuffer=std::move(bins);sortRankBuffer=std::move(ranks);}
	sortCapacity = allocEntries;
}

/**
 * @brief Whether the sort buffers can serve this frame's groups.
 * @details The sort passes need more than the buffers themselves: the build
 * pass writes the slot and key lists and reads them back as shader resources,
 * the scatter writes the sorted list and the vertex shader reads it, and the
 * histogram and the scatter write the bin and rank buffers. A buffer whose
 * view is missing makes the pass write nothing, so the views are part of the
 * check.
 *
 * The capacity is part of it too: the lists are sized by the biggest group,
 * and a group that outgrew the buffer would have the vertex shader read past
 * the end of the list. A rebuild that failed leaves the previous (smaller)
 * buffers in place, so the capacity has to be asked for explicitly instead of
 * being inferred from the buffers being there.
 *
 * @param a_maxEntries The biggest group of this frame, in entries.
 * @return True when the sort can run. False means the emitters fall back to
 *         additive drawing.
 */
bool GPUParticles::SortResourcesUsable(uint32_t a_maxEntries) const
{
	// No group, no sort, no fallback either: there is nothing to sort.
	if (a_maxEntries == 0)
		return true;

	// The lists have to be at least as long as the biggest group.
	if (sortCapacity < a_maxEntries)
		return false;

	if (!sortSlotBuffer || !sortKeyBuffer || !sortSortedSlotBuffer || !sortBinBuffer || !sortRankBuffer)
		return false;

	if (!sortSlotBuffer->srv || !sortSlotBuffer->uav)
		return false;
	if (!sortKeyBuffer->srv || !sortKeyBuffer->uav)
		return false;
	if (!sortSortedSlotBuffer->srv || !sortSortedSlotBuffer->uav)
		return false;
	if (!sortBinBuffer->srv || !sortBinBuffer->uav)
		return false;
	if (!sortRankBuffer->uav)
		return false;

	return true;
}

/**
 * @brief Sorts the particles of one render group back to front.
 * @details The group is sorted as ONE list: the emitters share the histogram and the
 * per bin counters, so their particles interleave by depth instead of one emitter's
 * whole block being drawn over the other's (docs/design/depth-sorting.md).
 *
 * The group wide histogram and the group wide per bin counters are what make
 * the sharing work: they are cleared once per group, and the group's emitters
 * all land in them, so the scan produces one list for the whole group.
 *
 * The list lives in the shared sort buffers, so one group is sorted and drawn before
 * the next one is sorted: the draw reads the list the passes just produced.
 */
void GPUParticles::SortRenderGroup(const RenderGroup& a_group)
{
	auto context = globals::d3d::context;
	if (!context || a_group.totalEntries == 0)
		return;
	const bool useBatchedSort = sortBuildBatchedCS && sortBatchedCB && !a_group.batchedSpans.empty();
	if (a_group.hasMesh) {
		for (auto index : a_group.emitters) {
			const bool ribbon = emitters[index].renderMode == RenderMode::Ribbon;
			if (!useBatchedSort && !MeshSortEmitterCB(index))
				throw std::runtime_error("Mesh sort publication unavailable before submission");
			if (ribbon && (!MeshSortEmitterCB(index) || !MeshSortRibbonOutputCB(index)))
				throw std::runtime_error("Mesh ribbon sort publication unavailable before submission");
		}
	}
	std::optional<GPUParticlesRibbon::ProducerBindings> ribbonSortBindings;
	if(ribbonConsumer.ready)ribbonSortBindings.emplace(context,std::array<ID3D11Resource*,5>{sortSlotBuffer->resource.get(),sortKeyBuffer->resource.get(),sortSortedSlotBuffer->resource.get(),sortBinBuffer->resource.get(),sortRankBuffer->resource.get()});

	// The compute stage's bindings are not covered by the post FX backup, and D3D11
	// refuses to have one buffer bound as an unordered access view while another pass
	// reads it through a shader resource view - the runtime silently drops the
	// conflicting view. Every pass therefore starts from a clean slate: the particle
	// buffer is still bound as a UAV from the simulation, the sort buffers are a UAV
	// in one pass and a read in the next, and none of that may overlap.
	const auto clearComputeState = [context]() {
		ID3D11UnorderedAccessView* nullViews[] = { nullptr, nullptr, nullptr, nullptr };
		context->CSSetUnorderedAccessViews(0, 4, nullViews, nullptr);
		ID3D11ShaderResourceView* nullReadViews[] = { nullptr, nullptr, nullptr, nullptr };
		context->CSSetShaderResources(0, 4, nullReadViews);
		ID3D11Buffer* nullConstantBuffers[] = { nullptr, nullptr };
		context->CSSetConstantBuffers(0, 2, nullConstantBuffers);
		context->CSSetShader(nullptr, nullptr, 0);
	};

	// The histogram and the per bin counters belong to the whole group, so they are
	// cleared once here rather than once per emitter: the bins of the previous frame
	// would otherwise still be in them, and the group's emitters have to land in ONE
	// histogram for the scan to produce one list for the group.
	{
		clearComputeState();
		const UINT zero[4] = { 0u, 0u, 0u, 0u };
		context->ClearUnorderedAccessViewUint(sortBinBuffer->uav.get(), zero);
		context->ClearUnorderedAccessViewUint(sortRankBuffer->uav.get(), zero);
	}

	if (useBatchedSort) {
		const uint32_t spanCount = static_cast<uint32_t>(a_group.batchedSpans.size());
		if (!GPUParticlesBatch::EnsureDynamicStructuredBuffer<GPUParticlesBatch::SortWorkSpan>(
				sortWorkSpanBuffer, sortWorkSpanCapacity, spanCount, "GPUParticles::SortWorkSpans"))
			return;
		GPUParticlesBatch::UploadDynamicStructuredBuffer<GPUParticlesBatch::SortWorkSpan>(
			*sortWorkSpanBuffer,
			std::span<const GPUParticlesBatch::SortWorkSpan>(a_group.batchedSpans),
			GPUParticlesBatch::DynamicTailPolicy::LeaveUninitialized);
		sortBatchedCB->Update(SortBatchedCBData{ spanCount, a_group.totalEntries, kMaxSortPrimitives, 0u });

		const uint32_t totalGroups = (a_group.totalEntries + kSortThreadGroupSize - 1) / kSortThreadGroupSize;

		// Pass 1a: 1 Dispatch for all non-Ribbon static + dynamic spans.
		{
			clearComputeState();
			ID3D11UnorderedAccessView* views[] = { sortSlotBuffer->uav.get(), sortKeyBuffer->uav.get() };
			context->CSSetUnorderedAccessViews(0, 2, views, nullptr);
			ID3D11ShaderResourceView* inputs[] = { particleBuffer->srv.get(), sortWorkSpanBuffer->srv.get() };
			context->CSSetShaderResources(0, 2, inputs);
			ID3D11Buffer* perFrameBuf = perFrameCB->CB();
			ID3D11Buffer* batchedBuf = sortBatchedCB->CB();
			context->CSSetConstantBuffers(1, 1, &perFrameBuf);
			context->CSSetConstantBuffers(2, 1, &batchedBuf);
			context->CSSetShader(sortBuildBatchedCS.get(), nullptr, 0);
			context->Dispatch(std::min(totalGroups, 1024u), (totalGroups + 1023u) / 1024u, 1);
			ID3D11Buffer* nullB2 = nullptr;
			context->CSSetConstantBuffers(2, 1, &nullB2);
		}

		// Pass 1b: Static Ribbon segments in this group (if any).
		if (a_group.hasRibbon) {
			for (uint32_t emitterIndex : a_group.emitters) {
				const auto& definition = emitters[emitterIndex];
				if (definition.renderMode != RenderMode::Ribbon)
					continue;
				const uint32_t entries = EmitterSortEntryCount(definition);
				const uint32_t groups = (entries + kSortThreadGroupSize - 1) / kSortThreadGroupSize;
				clearComputeState();
				ID3D11UnorderedAccessView* views[] = { sortSlotBuffer->uav.get(), sortKeyBuffer->uav.get() };
				context->CSSetUnorderedAccessViews(0, 2, views, nullptr);
				ID3D11Buffer* preparedEmitter = a_group.hasMesh ? MeshSortEmitterCB(emitterIndex) : nullptr;
				ID3D11Buffer* preparedRibbonOut = a_group.hasMesh ? MeshSortRibbonOutputCB(emitterIndex) : nullptr;
				ID3D11Buffer* constantBuffers[] = { preparedEmitter ? preparedEmitter : (ribbonConsumer.ready ? ribbonConsumer.emitters[emitterIndex]->CB() : emitterCB->CB()), perFrameCB->CB() };
				context->CSSetConstantBuffers(0, 2, constantBuffers);
				ID3D11ShaderResourceView* inputs[]{ ribbonRuntime.endpoints->srv.get(), ribbonRuntime.segments->srv.get() };
				context->CSSetShaderResources(0, 2, inputs);
				ID3D11Buffer* ribbonConstants[]{ ribbonConsumer.configurations[definition.ribbonDense]->CB(), preparedRibbonOut ? preparedRibbonOut : ribbonConsumer.outputs[definition.ribbonDense]->CB() };
				context->CSSetConstantBuffers(3, 2, ribbonConstants);
				context->CSSetShader(ribbonConsumer.sort.get(), nullptr, 0);
				context->Dispatch(std::min(groups, 1024u), (groups + 1023u) / 1024u, 1);
			}
			for (const auto& span : a_group.dynamicRibbonSpans) {
				if (span.dense >= ribbonRuntime.flows.size() || span.entries == 0u)
					continue;
				const uint32_t groups = (span.entries + kSortThreadGroupSize - 1u) / kSortThreadGroupSize;
				clearComputeState();
				ID3D11UnorderedAccessView* views[] = { sortSlotBuffer->uav.get(), sortKeyBuffer->uav.get() };
				context->CSSetUnorderedAccessViews(0, 2, views, nullptr);
				ID3D11Buffer* constantBuffers[] = { emitterCB->CB(), perFrameCB->CB() };
				context->CSSetConstantBuffers(0, 2, constantBuffers);
				ID3D11ShaderResourceView* inputs[]{ ribbonRuntime.endpoints->srv.get(), ribbonRuntime.segments->srv.get() };
				context->CSSetShaderResources(0, 2, inputs);
				ID3D11Buffer* ribbonConstants[]{ ribbonConsumer.configurations[span.dense]->CB(), ribbonConsumer.outputs[span.dense]->CB() };
				context->CSSetConstantBuffers(3, 2, ribbonConstants);
				context->CSSetShader(ribbonConsumer.sort.get(), nullptr, 0);
				context->Dispatch(std::min(groups, 1024u), (groups + 1023u) / 1024u, 1);
			}
		}

		EmitterData groupEmitterData{};
		groupEmitterData.maxParticles = a_group.totalEntries;
		groupEmitterData.groupParams = uint4(0u, a_group.totalEntries, 0u, kMaxSortPrimitives);
		emitterCB->Update(groupEmitterData);

		// Pass 2: 1 Dispatch for the entire group's histogram.
		{
			clearComputeState();
			ID3D11UnorderedAccessView* views[] = { sortBinBuffer->uav.get() };
			context->CSSetUnorderedAccessViews(0, 1, views, nullptr);
			ID3D11ShaderResourceView* keyViews[] = { sortKeyBuffer->srv.get() };
			context->CSSetShaderResources(0, 1, keyViews);
			ID3D11Buffer* constantBuffers[] = { emitterCB->CB(), perFrameCB->CB() };
			context->CSSetConstantBuffers(0, 2, constantBuffers);
			context->CSSetShader(sortHistogramCS.get(), nullptr, 0);
			context->Dispatch(std::min(totalGroups, 1024u), (totalGroups + 1023u) / 1024u, 1);
		}

		// Pass 3: Scan.
		{
			clearComputeState();
			ID3D11UnorderedAccessView* views[] = { sortBinBuffer->uav.get() };
			context->CSSetUnorderedAccessViews(0, 1, views, nullptr);
			context->CSSetShader(sortScanCS.get(), nullptr, 0);
			context->Dispatch(1, 1, 1);
		}

		// Pass 4: 1 Dispatch for the entire group's scatter.
		{
			clearComputeState();
			ID3D11UnorderedAccessView* views[] = { sortRankBuffer->uav.get(), sortSortedSlotBuffer->uav.get() };
			context->CSSetUnorderedAccessViews(0, 2, views, nullptr);
			ID3D11ShaderResourceView* readViews[] = { sortKeyBuffer->srv.get(), sortSlotBuffer->srv.get(), sortBinBuffer->srv.get() };
			context->CSSetShaderResources(0, 3, readViews);
			ID3D11Buffer* constantBuffers[] = { emitterCB->CB(), perFrameCB->CB() };
			context->CSSetConstantBuffers(0, 2, constantBuffers);
			context->CSSetShader(sortScatterCS.get(), nullptr, 0);
			context->Dispatch(std::min(totalGroups, 1024u), (totalGroups + 1023u) / 1024u, 1);
		}

		clearComputeState();
		return;
	}

	// Passes 1 and 2, once per emitter of the group. The emitter block has to be the
	// one being sorted: the build pass reads the slot range and the quota out of it,
	// and the camera position comes from the per frame block, which the draw loop has
	// already published.
	for (uint32_t emitterIndex : a_group.emitters) {
		const auto& definition = emitters[emitterIndex];
		if (!a_group.hasMesh && !ribbonConsumer.ready) emitterCB->Update(BuildEmitterData(definition, definition.previousWorldPosition, emitterIndex, definition.slotBase, 0));
		ID3D11Buffer* preparedEmitter = a_group.hasMesh ? MeshSortEmitterCB(emitterIndex) : ribbonConsumer.ready ? ribbonConsumer.emitters[emitterIndex]->CB() : emitterCB->CB();
		const bool ribbon = definition.renderMode == RenderMode::Ribbon;
		const uint32_t entries = EmitterSortEntryCount(definition);
		const uint32_t groups = (entries + kSortThreadGroupSize - 1) / kSortThreadGroupSize;

		// Pass 1: the slot list and the distance key of every entry. The entries go
		// into the group's list at this emitter's own offset inside it.
		{
			clearComputeState();
			ID3D11UnorderedAccessView* views[] = { sortSlotBuffer->uav.get(), sortKeyBuffer->uav.get() };
			context->CSSetUnorderedAccessViews(0, 2, views, nullptr);
			ID3D11Buffer* constantBuffers[] = { preparedEmitter, perFrameCB->CB() };
			context->CSSetConstantBuffers(0, 2, constantBuffers);
			if(ribbon){
				ID3D11ShaderResourceView* inputs[]{ribbonRuntime.endpoints->srv.get(),ribbonRuntime.segments->srv.get()};context->CSSetShaderResources(0,2,inputs);
				ID3D11Buffer* ribbonConstants[]{ribbonConsumer.configurations[definition.ribbonDense]->CB(),a_group.hasMesh?MeshSortRibbonOutputCB(emitterIndex):ribbonConsumer.outputs[definition.ribbonDense]->CB()};context->CSSetConstantBuffers(3,2,ribbonConstants);
				context->CSSetShader(ribbonConsumer.sort.get(),nullptr,0);context->Dispatch(std::min(groups,1024u),(groups+1023u)/1024u,1);
			}else{
				ID3D11ShaderResourceView* particleViews[] = { particleBuffer->srv.get() };context->CSSetShaderResources(0, 1, particleViews);
				context->CSSetShader(sortBuildCS.get(), nullptr, 0);context->Dispatch(std::min(groups,1024u),(groups+1023u)/1024u,1);
			}
		}

		// Pass 2: how many entries fall into each distance bin.
		{
			clearComputeState();
			ID3D11UnorderedAccessView* views[] = { sortBinBuffer->uav.get() };
			context->CSSetUnorderedAccessViews(0, 1, views, nullptr);
			ID3D11ShaderResourceView* keyViews[] = { sortKeyBuffer->srv.get() };
			context->CSSetShaderResources(0, 1, keyViews);
			ID3D11Buffer* constantBuffers[] = { preparedEmitter, perFrameCB->CB() };
			context->CSSetConstantBuffers(0, 2, constantBuffers);
			context->CSSetShader(sortHistogramCS.get(), nullptr, 0);
			context->Dispatch(std::min(groups, 1024u), (groups + 1023u) / 1024u, 1);
		}
	}

	// Pass 3: the base offset of every bin. One workgroup, so it is dispatched once -
	// and once is enough, because the histogram it reads is the group's.
	{
		clearComputeState();
		ID3D11UnorderedAccessView* views[] = { sortBinBuffer->uav.get() };
		context->CSSetUnorderedAccessViews(0, 1, views, nullptr);
		context->CSSetShader(sortScanCS.get(), nullptr, 0);
		context->Dispatch(1, 1, 1);
	}

	// Pass 4: the sorted list itself, once per emitter of the group. The counters
	// were cleared above, before the group's first emitter ran.
	for (uint32_t emitterIndex : a_group.emitters) {
		const auto& definition = emitters[emitterIndex];
		if (!a_group.hasMesh && !ribbonConsumer.ready) emitterCB->Update(BuildEmitterData(definition, definition.previousWorldPosition, emitterIndex, definition.slotBase, 0));
		ID3D11Buffer* preparedEmitter = a_group.hasMesh ? MeshSortEmitterCB(emitterIndex) : ribbonConsumer.ready ? ribbonConsumer.emitters[emitterIndex]->CB() : emitterCB->CB();
		const uint32_t entries = EmitterSortEntryCount(definition);
		const uint32_t groups = (entries + kSortThreadGroupSize - 1) / kSortThreadGroupSize;

		clearComputeState();
		ID3D11UnorderedAccessView* views[] = { sortRankBuffer->uav.get(), sortSortedSlotBuffer->uav.get() };
		context->CSSetUnorderedAccessViews(0, 2, views, nullptr);
		ID3D11ShaderResourceView* readViews[] = { sortKeyBuffer->srv.get(), sortSlotBuffer->srv.get(), sortBinBuffer->srv.get() };
		context->CSSetShaderResources(0, 3, readViews);
		ID3D11Buffer* constantBuffers[] = { preparedEmitter, perFrameCB->CB() };
		context->CSSetConstantBuffers(0, 2, constantBuffers);
		context->CSSetShader(sortScatterCS.get(), nullptr, 0);
		context->Dispatch(std::min(groups, 1024u), (groups + 1023u) / 1024u, 1);
	}

	// The sorted list is read by the vertex shader right after this returns, so the
	// passes have to let go of it: a buffer cannot stay bound as an unordered access
	// view while the vertex shader reads it.
	clearComputeState();
}

void GPUParticles::CreateCullingResources()
{
	// Sized to match CreateParticleBuffer so any slot index CullCS.hlsl writes is a valid
	// entry in the compact list.
	const uint32_t capacity = GetParticleCapacity();

	// Compact draw list: one uint per slot, written by CullCS.hlsl and read back by
	// RenderVS.hlsl on the culled path. The buffer is never cleared: the culling
	// pass only ever publishes the entries it filled this frame, and the draw is
	// told how many of them there are.
	// Hand-filled on purpose: Buffer.h's StructuredBufferDesc(UINT, bool) overload is
	// built for CPU-writable, SRV-only dynamic buffers and only adds
	// D3D11_BIND_UNORDERED_ACCESS when cpu_access is false - while unconditionally
	// setting CPUAccessFlags, which is itself illegal for D3D11_USAGE_DEFAULT. Either
	// way it cannot produce a buffer this pass needs, so the flags are spelled out
	// here instead. Same shape as CreateParticleBuffer above.
	D3D11_BUFFER_DESC visibleDesc{};
	visibleDesc.Usage = D3D11_USAGE_DEFAULT;
	visibleDesc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
	visibleDesc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
	visibleDesc.StructureByteStride = sizeof(uint32_t);
	visibleDesc.ByteWidth = static_cast<UINT>(sizeof(uint32_t) * capacity);
	visibleListBuffer = eastl::make_unique<Buffer>(visibleDesc, nullptr, "GPUParticles::VisibleList");

	D3D11_SHADER_RESOURCE_VIEW_DESC visibleSrvDesc{};
	visibleSrvDesc.Format = DXGI_FORMAT_UNKNOWN;
	visibleSrvDesc.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
	visibleSrvDesc.Buffer.FirstElement = 0;
	visibleSrvDesc.Buffer.NumElements = capacity;
	visibleListBuffer->CreateSRV(visibleSrvDesc);

	D3D11_UNORDERED_ACCESS_VIEW_DESC visibleUavDesc{};
	visibleUavDesc.Format = DXGI_FORMAT_UNKNOWN;
	visibleUavDesc.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
	visibleUavDesc.Buffer.FirstElement = 0;
	visibleUavDesc.Buffer.NumElements = capacity;
	visibleUavDesc.Buffer.Flags = 0;
	visibleListBuffer->CreateUAV(visibleUavDesc);
	logger::info("[GPU Particles] Culling: visible list ready");

	// Indirect draw arguments, laid out as kDrawArgsCount describes. The vertex
	// count is the quad's four corners and never changes, so it is seeded once
	// here; only the instance count is rewritten every frame.
	const uint32_t initialArgs[kDrawArgsCount] = { 4u, 0u, 0u, 0u };
	D3D11_SUBRESOURCE_DATA initialArgsData{};
	initialArgsData.pSysMem = initialArgs;

	D3D11_BUFFER_DESC argsDesc{};
	argsDesc.Usage = D3D11_USAGE_DEFAULT;
	argsDesc.BindFlags = D3D11_BIND_UNORDERED_ACCESS;
	argsDesc.ByteWidth = static_cast<UINT>(sizeof(uint32_t) * kDrawArgsCount);
	// DRAWINDIRECT_ARGS cannot be combined with a raw or structured view, so this
	// buffer never gets a UAV. The culling pass writes the visible count to a separate
	// counter buffer instead; CopySubresourceRegion moves it into the instance slot.
	argsDesc.MiscFlags = D3D11_RESOURCE_MISC_DRAWINDIRECT_ARGS;

	indirectArgsBuffer = eastl::make_unique<Buffer>(argsDesc, &initialArgsData, "GPUParticles::IndirectArgs");

	// Single-element counter the culling pass increments with InterlockedAdd. A plain
	// structured buffer has no DRAWINDIRECT_ARGS restriction, so it can carry a UAV.
	D3D11_BUFFER_DESC countDesc{};
	countDesc.Usage = D3D11_USAGE_DEFAULT;
	countDesc.BindFlags = D3D11_BIND_UNORDERED_ACCESS;
	countDesc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
	countDesc.StructureByteStride = sizeof(uint32_t);
	countDesc.ByteWidth = sizeof(uint32_t);
	countBuffer = eastl::make_unique<Buffer>(countDesc, nullptr, "GPUParticles::Count");

	D3D11_UNORDERED_ACCESS_VIEW_DESC countUavDesc{};
	countUavDesc.Format = DXGI_FORMAT_UNKNOWN;
	countUavDesc.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
	countUavDesc.Buffer.FirstElement = 0;
	countUavDesc.Buffer.NumElements = 1;
	countUavDesc.Buffer.Flags = 0;
	countBuffer->CreateUAV(countUavDesc);

	// Staging mirror of the counter, so the visible list length can be read back on the
	// CPU. Its descriptor mirrors countBuffer, which is what CopyResource requires of the
	// pair, and D3D11_USAGE_STAGING plus D3D11_CPU_ACCESS_READ is the only combination Map
	// can open with D3D11_MAP_READ.
	D3D11_BUFFER_DESC countStagingDesc{};
	countStagingDesc.Usage = D3D11_USAGE_STAGING;
	countStagingDesc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
	countStagingDesc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
	countStagingDesc.StructureByteStride = sizeof(uint32_t);
	countStagingDesc.ByteWidth = sizeof(uint32_t);
	countStagingBuffer = eastl::make_unique<Buffer>(countStagingDesc, nullptr, "GPUParticles::CountStaging");

	logger::info("[GPU Particles] Culling: args ready");
}

void GPUParticles::CreateShaders()
{
	if (shaderCompilationAttempted)
		return;
	shaderCompilationAttempted = true;
	CreateUpdateShaders();
	try {
	// Culling is disabled (docs/design/culling-indirect.md section 20.16): the engine / CS
	// already removes off screen particles, so neither the extra VS variant nor CullCS.hlsl
	// is compiled. Both lines below are kept so the pass can be restored as a block.
//	// RenderVS.hlsl is compiled twice: once for the fallback path that draws every
//	// slot, and once with the compacted list indirection that CullCS.hlsl feeds.
//	// Both variants stay in one file so the billboard maths cannot drift apart.
//	const std::vector<std::pair<const char*, const char*>> culledDefines{ { "GPUPARTICLES_VISIBLE_LIST", "1" } };

	renderVS.attach(static_cast<ID3D11VertexShader*>(Util::CompileShader(L"Data\\Shaders\\GPUParticles\\RenderVS.hlsl", {}, "vs_5_0")));
//	renderVSCulled.attach(static_cast<ID3D11VertexShader*>(Util::CompileShader(L"Data\\Shaders\\GPUParticles\\RenderVS.hlsl", culledDefines, "vs_5_0")));
	// The depth sorted variant: same file, one more define, so the billboard maths is
	// literally the same code that draws the unsorted list (docs/design/depth-sorting.md).
	const std::vector<std::pair<const char*, const char*>> sortedDefines{ { "GPUPARTICLES_SORTED_LIST", "1" } };
	renderVSSorted.attach(static_cast<ID3D11VertexShader*>(Util::CompileShader(L"Data\\Shaders\\GPUParticles\\RenderVS.hlsl", sortedDefines, "vs_5_0")));
	const std::vector<std::pair<const char*, const char*>> batchedDefines{ { "GPUPARTICLES_BATCHED_SLABS", "1" } };
	renderVSBatchedSlabs.attach(static_cast<ID3D11VertexShader*>(Util::CompileShader(L"Data\\Shaders\\GPUParticles\\RenderVS.hlsl", batchedDefines, "vs_5_0")));

	// The scene lighting. The SSGI feature, the volumetric shadow feature and the
	// skylighting feature each contribute one term, and each is compiled in only when
	// its feature is loaded: the shader then HAS the term, and the resources behind it
	// are bound by Draw(). A feature that is not loaded leaves its term out and the
	// rest of the lighting is unaffected (docs/design/particle-lighting.md).
	//
	// The skylighting term is the sky's visibility at the particle's own position, and
	// it needs the probe grid to be there: without the grid the shader would sample an
	// empty texture, read a zero SH out of it and take the sky's visibility to be zero
	// - which would put the ambient out rather than leave it alone. The feature's
	// resources are set up before this one (the feature list has the skylighting
	// feature first), so the grid is there by the time the shaders are compiled.
	//
	// The features are loaded before the resources are set up, so their state is final
	// by the time the shaders are compiled.
	std::vector<std::pair<const char*, const char*>> lightingDefines{ { "GPUPARTICLES_SCENE_VOLUMETRIC_FOG", "1" } };
	if (globals::features::exponentialHeightFog.loaded)
		lightingDefines.push_back({ "EXP_HEIGHT_FOG", nullptr });
	if (globals::features::ibl.loaded)
		lightingDefines.push_back({ "IBL", nullptr });
	if (globals::features::screenSpaceGI.loaded)
		lightingDefines.push_back({ "SSGI", nullptr });
	if (globals::features::volumetricShadows.loaded)
		lightingDefines.push_back({ "VOLUMETRIC_SHADOWS", nullptr });
	if (globals::features::skylighting.loaded && globals::features::skylighting.texProbeArray)
		lightingDefines.push_back({ "SKYLIGHTING", nullptr });

	// The clip probe owns u1/u2 and must not request SV_Target1.
	auto probeDefines = lightingDefines;
	probeDefines.emplace_back("GPUPARTICLES_CLIP_PROBE", "1");
	if (settings.TransparentMotionVectors)
		lightingDefines.emplace_back("GPUPARTICLES_TRANSPARENT_MOTION", "1");
	renderPS.attach(static_cast<ID3D11PixelShader*>(Util::CompileShader(L"Data\\Shaders\\GPUParticles\\RenderPS.hlsl", lightingDefines, "ps_5_0")));
	renderPSProbe.attach(static_cast<ID3D11PixelShader*>(Util::CompileShader(L"Data\\Shaders\\GPUParticles\\RenderPS.hlsl", probeDefines, "ps_5_0")));
//	cullCS.attach(static_cast<ID3D11ComputeShader*>(Util::CompileShader(L"Data\\Shaders\\GPUParticles\\CullCS.hlsl", {}, "cs_5_0")));
	// The four sort passes (docs/design/depth-sorting.md): build the list and the keys,
	// count the bins, turn the counts into offsets, scatter the list into order.
	const std::vector<std::pair<const char*, const char*>> batchedSortDefines{ { "GPUPARTICLES_BATCHED_SORT", "1" } };
	sortBuildCS.attach(static_cast<ID3D11ComputeShader*>(Util::CompileShader(L"Data\\Shaders\\GPUParticles\\SortBuildCS.hlsl", {}, "cs_5_0")));
	sortBuildBatchedCS.attach(static_cast<ID3D11ComputeShader*>(Util::CompileShader(L"Data\\Shaders\\GPUParticles\\SortBuildCS.hlsl", batchedSortDefines, "cs_5_0")));
	sortHistogramCS.attach(static_cast<ID3D11ComputeShader*>(Util::CompileShader(L"Data\\Shaders\\GPUParticles\\SortHistogramCS.hlsl", {}, "cs_5_0")));
	sortScanCS.attach(static_cast<ID3D11ComputeShader*>(Util::CompileShader(L"Data\\Shaders\\GPUParticles\\SortScanCS.hlsl", {}, "cs_5_0")));
	sortScatterCS.attach(static_cast<ID3D11ComputeShader*>(Util::CompileShader(L"Data\\Shaders\\GPUParticles\\SortScatterCS.hlsl", {}, "cs_5_0")));

	// The fixed world anchor probe. ONE file, TWO stages: the pixel stage reads the
	// directional shadow light data at t98, which a vertex shader cannot address,
	// so the stage define (VSHADER / PSHADER, added by Util::CompileShader) picks
	// the half of the file that is compiled.
	//
	// The probe is a DIAGNOSTIC: losing it costs the fixed world anchor readout and
	// nothing else, so a failure is a warning rather than a failure of the feature.
	anchorProbeVS.attach(static_cast<ID3D11VertexShader*>(Util::CompileShader(L"Data\\Shaders\\GPUParticles\\ShadowAnchorProbe.hlsl", {}, "vs_5_0")));
	anchorProbePS.attach(static_cast<ID3D11PixelShader*>(Util::CompileShader(L"Data\\Shaders\\GPUParticles\\ShadowAnchorProbe.hlsl", {}, "ps_5_0")));
	if (!anchorProbeVS || !anchorProbePS)
		logger::warn("[GPU Particles] The fixed world anchor probe failed to compile; the anchor readout will not have numbers");

	if (!renderVS || !renderPS || !simulateCS || !emitCS)
		logger::error("[GPU Particles] One or more shaders failed to compile, the feature will not draw");
	// The clip probe is a diagnostic: losing it costs the GPU position readout and nothing else.
	if (!renderPSProbe)
		logger::warn("[GPU Particles] RenderPS clip probe failed to compile; the GPU position readout is unavailable");
	// The sort is optional in the same way: without it the alpha and premultiplied
	// emitters draw additively, which is wrong but stable. The additive ones are
	// unaffected either way, so a missing sort never costs the whole feature.
	if (!renderVSSorted || !sortBuildCS || !sortHistogramCS || !sortScanCS || !sortScatterCS)
		logger::warn("[GPU Particles] The depth sort shaders failed to compile; emitters asking for BlendMode = Alpha or Premultiplied will draw additively");
	// Only the culling pass is lost here, so the draw simply falls back to the full
	// slot range instead of dropping the whole feature.
//	if (!renderVSCulled || !cullCS)
//		logger::warn("[GPU Particles] Culling shaders failed to compile, drawing every slot instead");
	} catch (const std::exception& e) {
		logger::error("[GPU Particles] Shader compilation threw ({}); the feature will not draw", e.what());
		renderVS = nullptr;
		renderVSCulled = nullptr;
		renderVSSorted = nullptr;
		renderPS = nullptr;
		renderPSProbe = nullptr;
		cullCS = nullptr;
		sortBuildCS = nullptr;
		sortBuildBatchedCS = nullptr;
		sortHistogramCS = nullptr;
		sortScanCS = nullptr;
		sortScatterCS = nullptr;
		anchorProbeVS = nullptr;
		anchorProbePS = nullptr;
	}
}

namespace
{
	/**
	 * @brief The engine's post processing entry point, hooked from here when
	 *        this feature owns the call site.
	 * @details The particle draw runs first and the engine's own function
	 *          afterwards, so the particles are in the colour buffer before the
	 *          upscale and before the tone mapping.
	 */
	struct Main_PostProcessing
	{
		static void thunk(RE::ImageSpaceManager* a_this, uint32_t a3, RE::RENDER_TARGET a_target, void* a4, bool a5)
		{
			globals::features::gpuParticles.DrawForPostProcess(a_target);
			func(a_this, a3, a_target, a4, a5);
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};
}

void GPUParticles::PostPostLoad()
{
	// The engine's post processing entry point is a single call instruction, and
	// two features patching the same call instruction means one of them silently
	// stops running. The ownership is therefore explicit:
	//
	//   * the upscaling feature is loaded -> it owns the call site and calls
	//     into this feature (Features/Upscaling.cpp);
	//   * the upscaling feature is not loaded but the HDR display feature is ->
	//     the HDR display feature owns the call site and calls into this
	//     feature (Features/HDRDisplay.cpp);
	//   * neither of them is loaded -> this feature owns the call site and
	//     installs the hook below.
	//
	// All three end up at the same point in the frame, so the particles are
	// drawn after the scene's ambient occlusion and its fog in every
	// configuration.
	if (globals::features::upscaling.loaded || globals::features::hdrDisplay.loaded) {
		logger::info("[GPU Particles] The post processing draw runs through the {} feature's hook",
			globals::features::upscaling.loaded ? "upscaling" : "HDR display");
		return;
	}

	logger::info("[GPU Particles] Installing the post processing draw hook");
	stl::write_thunk_call<Main_PostProcessing>(REL::RelocationID(100430, 107148).address() + REL::Relocate(0x1F0, 0x1E7));
}

void GPUParticles::OnDeferredPassEnded()
{
	// The viewport the scene was rasterised with. The post processing pass runs
	// with the viewport of whatever the engine did last - the volumetric
	// lighting pass runs at half resolution - and a viewport that does not
	// match the one the scene was drawn with maps NDC differently, which shifts
	// every particle by that difference. The scene's own viewport is therefore
	// captured here, where the scene was drawn.
	auto context = globals::d3d::context;
	if (!context)
		return;

	UINT viewportCount = 1;
	D3D11_VIEWPORT viewport{};
	context->RSGetViewports(&viewportCount, &viewport);
	if (viewportCount == 0) {
		drawGate.CaptureViewport(GPUParticlesUtil::SceneViewport{}, globals::state ? globals::state->frameCount : 0);
		return;
	}

	GPUParticlesUtil::SceneViewport sceneViewport{};
	sceneViewport.x = viewport.TopLeftX;
	sceneViewport.y = viewport.TopLeftY;
	sceneViewport.width = viewport.Width;
	sceneViewport.height = viewport.Height;
	sceneViewport.minDepth = viewport.MinDepth;
	sceneViewport.maxDepth = viewport.MaxDepth;
	drawGate.CaptureViewport(sceneViewport, globals::state ? globals::state->frameCount : 0);
}

void GPUParticles::DrawForPostProcess(RE::RENDER_TARGET a_target)
{
	if (!loaded || !settings.Enabled)
		return;

	auto state = globals::state;
	if (!state)
		return;

	// Compatibility update is independent of every late display prerequisite.
	EnsureUpdatedForFrame(GPUParticlesFrame::Phase::LateFallback);

	auto renderer = globals::game::renderer;
	if (!renderer)
		return;

	// The draw goes into the MAIN render target, because that is the texture the
	// upscale and the post processing chain read: Upscaling::Upscale() reads
	// main.texture, and it runs right after this call.
	//
	// The engine's own argument - the target the post processing entry point was
	// given - is not consumed by this draw: the particles go into the MAIN render
	// target, and the local input contract (the upscale reads main.texture)
	// therefore does not require the two to be the same render target view.
	// Demanding that equality was not a requirement of anything this code depends
	// on: if the two differ, the old gate rejected the draw, and because the
	// rejection happened before Draw(), it also prevented the first pool rebuild.
	//
	// What is checked here is the contract the draw itself depends on: the render
	// target the draw binds has to exist and be usable. That is a property of the
	// resource the draw reads, and it is the check that keeps a draw into a
	// missing target from happening.
	const auto& renderTargets = renderer->GetRuntimeData().renderTargets;
	auto& main = renderTargets[RE::RENDER_TARGETS::kMAIN];
	const bool mainReady = main.RTV != nullptr && main.texture != nullptr;
	const bool targetChanged = lastPostProcessTarget != a_target || lastPostProcessTargetReady != mainReady;

	GPUParticlesUtil::PostProcessDrawGate::Inputs inputs{};
	inputs.frame = state->frameCount;
	inputs.featureEnabled = settings.Enabled;
	inputs.menuOpen = state->IsMainOrLoadingMenuOpen();
	inputs.cameraPresent = RE::Main::WorldRootCamera() != nullptr;
	inputs.targetReady = mainReady;

	auto decision = drawGate.Evaluate(inputs);
	if (decision == GPUParticlesUtil::PostProcessDrawGate::Decision::AlreadyDrawn) {
		// A second call in the same frame. The particles are already on the
		// screen, so this is a repeat and not a state change: it neither logs
		// nor updates the recorded decision, which would otherwise oscillate
		// between "drawn" and "already drawn" and log every frame.
		return;
	}

	// The viewport has to fit into the target the draw goes into. A viewport
	// that reaches past the target would put the sprites outside the render
	// target, and the simulation would have produced a whole batch of particles
	// that cannot be drawn. The check is therefore here, BEFORE the draw and
	// therefore before the simulation, and not after it.
	if (decision == GPUParticlesUtil::PostProcessDrawGate::Decision::Draw && main.texture) {
		D3D11_TEXTURE2D_DESC targetDesc{};
		main.texture->GetDesc(&targetDesc);
		const auto& captured = drawGate.Viewport();
		const bool fits = captured.x >= 0.0f && captured.y >= 0.0f &&
		                   captured.x + captured.width <= static_cast<float>(targetDesc.Width) &&
		                   captured.y + captured.height <= static_cast<float>(targetDesc.Height);
		if (!fits)
			decision = GPUParticlesUtil::PostProcessDrawGate::Decision::InvalidViewport;
	}

	const bool decisionChanged = decision != lastPostProcessDecision;
	lastPostProcessDecision = decision;
	lastPostProcessTarget = a_target;
	lastPostProcessTargetReady = mainReady;
	if (decision != GPUParticlesUtil::PostProcessDrawGate::Decision::Draw) {
		// A frame that drew nothing has to say why, but only when the reason
		// CHANGES: a log line every frame is a frame rate problem of its own,
		// and the reason does not change from one frame to the next.
		if (decisionChanged || targetChanged) {
			logger::info("[GPU Particles] The post processing draw was skipped: {} (target={} mainReady={})",
				GPUParticlesUtil::PostProcessDrawGate::DecisionName(decision),
				static_cast<uint32_t>(a_target),
				mainReady);
		}
		return;
	}

	// Marked before the draw, not after: the draw simulates the particles, and a
	// half finished simulation must not be started a second time in the same
	// frame. This records the ATTEMPT, not a success.
	drawGate.MarkDrawAttempted(state->frameCount);
	// The draw must not take the game down with it: this runs inside the
	// engine's post processing call, and an exception that escapes here would
	// unwind through the engine's own frame code.
	try {
		Draw();
	} catch (const std::exception& e) {
		logger::error("[GPU Particles] The post processing draw failed ({}); the frame continues without the particles", e.what());
	} catch (...) {
		logger::error("[GPU Particles] The post processing draw failed with an unknown error; the frame continues without the particles");
	}
	FinishMeshSunShadowCapture();
	// Separate consumer: sprite/Volume/camera/point-light failures must not hide a valid L4 field.
	DrawTransmittanceDiagnostic(main.RTV);
}

void GPUParticles::CreateUpdateShaders()
{
	if (updateShaderCompilationAttempted)
		return;
	updateShaderCompilationAttempted = true;
	try {
	simulateCS.attach(static_cast<ID3D11ComputeShader*>(Util::CompileShader(L"Data\\Shaders\\GPUParticles\\SimulateCS.hlsl", {}, "cs_5_0")));
	emitCS.attach(static_cast<ID3D11ComputeShader*>(Util::CompileShader(L"Data\\Shaders\\GPUParticles\\EmitCS.hlsl", {}, "cs_5_0")));
	clearSlabCS.attach(static_cast<ID3D11ComputeShader*>(Util::CompileShader(L"Data\\Shaders\\GPUParticles\\ClearSlabCS.hlsl", {}, "cs_5_0")));
	emitBatchedCS.attach(static_cast<ID3D11ComputeShader*>(Util::CompileShader(L"Data\\Shaders\\GPUParticles\\EmitBatchedCS.hlsl", {}, "cs_5_0")));
	simulateBatchedCS.attach(static_cast<ID3D11ComputeShader*>(Util::CompileShader(L"Data\\Shaders\\GPUParticles\\SimulateBatchedCS.hlsl", {}, "cs_5_0")));
	if (!clearSlabCB) {
		clearSlabCB = eastl::make_unique<ConstantBuffer>(ConstantBufferDesc<ClearSlabData>(), "GPUParticles::ClearSlabCB");
	}
	if (!emitBatchedCB) {
		emitBatchedCB = eastl::make_unique<ConstantBuffer>(ConstantBufferDesc<EmitBatchedCBData>(), "GPUParticles::EmitBatchedCB");
	}
	if (!simulateBatchedCB) {
		simulateBatchedCB = eastl::make_unique<ConstantBuffer>(ConstantBufferDesc<SimulateBatchedCBData>(), "GPUParticles::SimulateBatchedCB");
	}
	} catch (const std::exception& e) {
		simulateCS = nullptr;
		emitCS = nullptr;
		clearSlabCS = nullptr;
		emitBatchedCS = nullptr;
		simulateBatchedCS = nullptr;
		logger::error("[GPU Particles] Update shader compilation failed ({}); retry requires invalidation", e.what());
	} catch (...) {
		simulateCS = nullptr;
		emitCS = nullptr;
		clearSlabCS = nullptr;
		emitBatchedCS = nullptr;
		simulateBatchedCS = nullptr;
	}
}

bool GPUParticles::PrepareParticleUpdate()
{
	if (!loaded || !settings.Enabled)
		return false;

	auto context = globals::d3d::context;
	if (!context)
		return false;

	// A definition reload invalidates even an identically sized pool: old live slots
	// must not survive under new emitters, partitions or restarted emission timelines.
	// Otherwise the buffers are sized from the slot range the loaded emitters occupy,
	// and that range moves when ParticleCapacity
	// changes (the slider settled, a hand edited settings file was reloaded, a settings
	// profile was applied) or when an emitter's requested MaxParticles changes.
	// Reloading the emitters re-clamps every INI slot count against the new capacity,
	// which is what lets raising it also un-truncate an emitter that asks for more
	// particles.
	if (particlePoolRebuildPending || quotaCapacity != GetParticleCapacity() || bufferCapacity != ComputeTotalSlots() ||
		bufferEmitterCount != static_cast<uint32_t>(emitters.size())) {
		particlePoolRebuildPending = true;
		// Re-run the FCFS allocation first: it re-reads ParticleCapacity and hands every
		// emitter a fresh quota, so the slot ranges the buffers are rebuilt from match the
		// new capacity. Rebuilding against the stale quotas would write the freelist out
		// of bounds when the capacity shrank (the buffers would already be sized to the
		// smaller total) - the crash fixed in docs/particle-emission-pool.md section 12.5.
		// The assets stay loaded: a capacity change does not edit any DDS or CSV, and
		// re-reading them on a slider drag would hitch for nothing.
		try {
			if (quotaCapacity != GetParticleCapacity()) {
				LoadEmitters(false);
			}
			CreateParticleBuffer();
		} catch (const std::exception& e) {
			logger::error("[GPU Particles] Particle buffer rebuild failed ({}); skipping particles this frame and retrying next frame", e.what());
			return false;
		} catch (...) {
			logger::error("[GPU Particles] Particle buffer rebuild failed with an unknown error; skipping particles this frame and retrying next frame");
			return false;
		}
		// The culling buffers are optional and currently unused: culling is disabled
		// (docs/design/culling-indirect.md section 20.16), so a rebuild is skipped rather
		// than recreating buffers nothing reads.
//		try {
//			CreateCullingResources();
//		} catch (const std::exception& e) {
//			logger::error("[GPU Particles] Culling resources failed ({}); drawing every slot instead", e.what());
//			visibleListBuffer = nullptr;
//			indirectArgsBuffer = nullptr;
//			countBuffer = nullptr;
//			countStagingBuffer = nullptr;
//		}
	}

	PrepareRibbonResources();
	PrepareMeshResources();
	if (emitters.empty() || !emitterCB || !perFrameCB)
		return false;

	BuildRenderGroups();
	updatedSlotCount = std::min(ComputeTotalSlots(), bufferCapacity);
	if (updatedSlotCount == 0)
		return ribbonRuntime.available;
	if (!particleBuffer || !deadListBuffer || !deadCountBuffer)
		return false;
	if (!simulateCS || !emitCS)
		CreateUpdateShaders();
	CreateCrossShaders();
	return simulateCS && emitCS;
}

void GPUParticles::SynchronizePausedSources()
{
	for (auto& definition : emitters) {
		definition.previousWorldPosition = ResolveWorldOrigin(definition);
		definition.emitterInitialized = true;
	}
}

RE::ObjectRefHandle GPUParticles::NativeEmitterSource(const EmitterDefinition& definition) const
{
	if (definition.attachNode) {
		auto owner = definition.attachOwner.get();
		return owner && owner->Get3D() == definition.attachRootIdentity ? definition.attachOwner : RE::ObjectRefHandle{};
	}
	if (settings.FollowPlayer && !sourceOverride) {
		if (auto* player = RE::PlayerCharacter::GetSingleton(); player && player->IsHandleValid())
			return player->GetHandle();
	}
	return {};
}

void GPUParticles::AdvanceParticles(float deltaTime)
{
	const bool nativeEvents = std::any_of(emitters.begin(), emitters.end(), [](const auto& emitter) {
		return emitter.quota && emitter.burstCount && emitter.triggerEvent != GPUParticlesNativeInputs::TriggerEvent::None;
	});
	const bool nativeVelocity = std::any_of(emitters.begin(), emitters.end(), [](const auto& emitter) {
		return emitter.quota && emitter.sourceVelocityScale != 0.0f;
	});
	const auto scene = nativeEvents || nativeVelocity ? GPUParticlesContact::CurrentScene() : GPUParticlesContact::Scene{};
	auto& nativeInputs = GPUParticlesNativeInputs::Inputs::Get();
	if (scene) {
		const auto updateThread = REX::W32::GetCurrentThreadId();
		static uint32_t reportedThread = 0;
		if (std::exchange(reportedThread, updateThread) != updateThread) {
			const auto mainThread = nativeInputs.GameThreadID();
			logger::info("[GPU Particles] Native emitter inputs: installed={} main_thread={} update_thread={} actor_read_allowed={}",
				mainThread != 0, mainThread, updateThread, mainThread == updateThread);
		}
	}
	const auto native = nativeInputs.BeginUpdate(
		{ frameLifecycle.Generation(), scene.epoch, scene.cell, scene.worldspace }, deltaTime > 0.0f, nativeEvents);
	if ((TotalContactSlots() != 0 || nativeContact) && !PrepareNativeContactFrame(deltaTime, false))
		throw std::runtime_error("native collision publication revoked before pool recovery");
	auto context = globals::d3d::context;
	auto* profiler = globals::profiler;
	if (meshSceneCapture.HasActiveTargets())
		meshSceneCapture.FinalizeForEmit(globals::d3d::device, context, meshEmission);
	const bool diagnosticFrame = updatePanelVisible && (updateTiming.frameIndex % 30) == 0;
	for (size_t emitterIndex = 0; emitterIndex < emitters.size(); ++emitterIndex) {
		if (emitterIndex < staticUpdatedByUnifiedBatch.size() && staticUpdatedByUnifiedBatch[emitterIndex] != 0u)
			continue;
		auto& definition = emitters[emitterIndex];
		const uint32_t quota = definition.quota;
		const bool isRibbon = definition.renderMode == RenderMode::Ribbon;
		if (isRibbon && (definition.ribbon.source == GPUParticlesRibbon::SourceKind::SourceHistory ||
			!ribbonRuntime.available || definition.ribbonDense >= ribbonRuntime.flows.size() ||
			ribbonRuntime.flows[definition.ribbonDense].data.publication.x != globals::state->frameCount))
			continue;
		const bool isMesh = definition.renderMode == RenderMode::Mesh;
		const bool updateMesh = isMesh && MeshReady(static_cast<uint32_t>(emitterIndex));
		if (isMesh && !updateMesh) { definition.pendingManualBursts = 0; definition.lastSpawnCount = 0; continue; }
		std::optional<GPUParticlesRibbon::ProducerBindings> meshBindings;
		if (updateMesh) meshBindings.emplace(context, std::array<ID3D11Resource*, 5>{particleBuffer->resource.get(), deadListBuffer->resource.get(), deadCountBuffer->resource.get(), meshRuntime->states->WritableResources()[0], nullptr});
		const bool isCross = definition.renderMode == RenderMode::CrossBillboard;
		bool updateCross = isCross && quota != 0 && CrossReady();
		if (updateCross) {
			try {
				crossEmitterCB->Update(crossSnapshot[emitterIndex]);
				ID3D11Buffer* crossConstant = crossEmitterCB->CB();
				context->CSSetConstantBuffers(2, 1, &crossConstant);
				ID3D11UnorderedAccessView* crossOutput = crossStateBuffer->uav.get();
				context->CSSetUnorderedAccessViews(3, 1, &crossOutput, nullptr);
			} catch (const std::exception& error) {
				crossAvailable = false;
				updateCross = false;
				logger::error("[GPU Particles] Cross emitter upload failed: {}; Cross disabled until matching pool rebuild", error.what());
			}
		}

		// Manual bursts are taken before the starvation check below, so a trigger aimed at
		// an emitter the pool starved is dropped instead of piling up until the pool frees
		// up. That is the same "truncated, never queued" rule every other over budget spawn
		// follows here (section 5.4). Taking it as a count rather than a flag is what lets
		// three triggers in one frame still produce three bursts.
		const auto source = quota && (definition.sourceVelocityScale != 0.0f ||
			(definition.burstCount && definition.triggerEvent != GPUParticlesNativeInputs::TriggerEvent::None)) ?
			NativeEmitterSource(definition) : RE::ObjectRefHandle{};
		// Notices collected before a Ribbon's automatic rebind cannot target that new node.
		const uint32_t sceneEventBursts = definition.burstCount && !(isRibbon && definition.ribbonSourceRebound) ?
			native.ManualBursts(definition.triggerEvent, source) : 0;
		const auto manualBursts = static_cast<uint32_t>(std::min<uint64_t>(uint64_t(definition.pendingManualBursts) + sceneEventBursts, UINT32_MAX));
		if (definition.contactBase == UINT32_MAX) definition.pendingManualBursts = 0;

		if (quota == 0)
			continue;

		if (definition.contactBase != UINT32_MAX) {
			const auto nativeSource = native.TicketFor(source);
			definition.nativeContactBursts.Observe(nativeSource, sceneEventBursts);
			const uint32_t index = static_cast<uint32_t>(emitterIndex);
			const bool matched = !updateMesh || (meshRuntime && meshRuntime->committed && meshRuntime->states &&
				meshRuntime->states->Ready(meshMainGeneration, updateTiming.frameIndex));
			if ((!isCross || updateCross) && matched)
				AdvanceNativeContactEmitter(definition, index, updateMesh ? 2u : updateCross ? 1u : 0u, deltaTime,
					native.InheritedVelocity(source, definition.sourceVelocityScale), nativeSource);
			if (updateCross) {
				ID3D11UnorderedAccessView* empty = nullptr;
				ID3D11Buffer* emptyConstant = nullptr;
				context->CSSetUnorderedAccessViews(3, 1, &empty, nullptr);
				context->CSSetConstantBuffers(2, 1, &emptyConstant);
			}
			continue;
		}

		// CPU side emission state, all of it per emitter. The origin is resolved in
		// world space because that is the space the shaders interpolate between
		// (section 4.2), and the recorded previous origin is one frame behind on
		// purpose: EmitterData carries that value, so the block has to be uploaded
		// before it is replaced.
		const auto* ribbonData = isRibbon ? &ribbonRuntime.flows[definition.ribbonDense].data : nullptr;
		const float3 worldOrigin = ribbonData ? float3(ribbonData->currentSource.x, ribbonData->currentSource.y, ribbonData->currentSource.z) : ResolveWorldOrigin(definition);
		if (ribbonData)
			definition.previousWorldPosition = float3(ribbonData->previousSource.x, ribbonData->previousSource.y, ribbonData->previousSource.z);
		if (!definition.emitterInitialized) {
			// First frame, or the first frame after the emitters were reloaded: prev == cur
			// makes the interpolation degenerate to "spawn at the current origin", instead
			// of dragging particles in from wherever the emitter used to be, and it keeps
			// the distance mode from charging this frame for a move it never saw.
			definition.previousWorldPosition = worldOrigin;
			definition.emitterInitialized = true;
		}

		// World units the origin actually travelled since the previous frame: the distance
		// mode's input. Measured before the emitter block is built, because that block
		// still carries the previous origin on purpose (section 4.2).
		const float travelDistance = (worldOrigin - definition.previousWorldPosition).Length();

		// The rate modes and the bursts are kept separate here because they answer to
		// different rules: the rates share one remainder accumulator and are clipped by
		// maxSpawnPerFrame, while a burst is a discrete event that only the quota may
		// clip. Their sum is what EmitCS.hlsl dispatches over, and it must stay inside
		// this emitter's own slot range, so the quota clamps the total.
		const float emissionArea = definition.spawnRateArea > 0.0f ? ResolveEmissionSurfaceArea(definition, emitterIndex) : 0.0f;
		uint64_t ribbonLogicalRate = 0;
		if (isRibbon) {
			float accumulator = definition.emissionAccumulator;
			if (deltaTime > 0.0f) accumulator += std::max(definition.spawnRate, 0.0f) * deltaTime;
			if (deltaTime > 0.0f && emissionArea > 0.0f && definition.spawnRateArea > 0.0f) accumulator += definition.spawnRateArea * emissionArea * deltaTime;
			if (travelDistance > 0.0f) accumulator += std::max(definition.spawnRateDistance, 0.0f) * travelDistance;
			const double whole = std::floor(double(accumulator));
			if (!std::isfinite(whole) || whole < 0 || whole >= double(UINT64_MAX)) {
				InvalidateRibbon(false);
				continue;
			}
			ribbonLogicalRate = static_cast<uint64_t>(whole);
		}
		GPUParticlesKernel::EmissionClockState clock{
			definition.emissionAccumulator,
			definition.burstTimer,
			definition.burstsFired
		};
		const uint64_t manualBurst = static_cast<uint64_t>(manualBursts) * static_cast<uint64_t>(definition.burstCount);
		const auto sched = AdvanceEmissionSchedule(
			definition, clock, deltaTime, travelDistance, emissionArea, 1.0f, quota, manualBurst);
		definition.emissionAccumulator = clock.accumulator;
		definition.burstTimer = clock.burstTimer;
		definition.burstsFired = clock.burstsFired;
		const uint32_t autoBurst = sched.autoBurst;
		uint32_t spawnCount = isCross && !updateCross ? 0u : sched.totalSpawnCount;
		if (isRibbon && (manualBurst > UINT64_MAX - autoBurst || ribbonLogicalRate > UINT64_MAX - manualBurst - autoBurst)) {
			InvalidateRibbon(false);
			continue;
		}
		const bool updateRibbon = isRibbon && BeginRibbonBirths(definition, ribbonLogicalRate + autoBurst + manualBurst, spawnCount);
		// Panel readout: what this emitter actually got to spawn once the quota had its say,
		// which is what makes "the pool capped me" visible next to the live count below.
		definition.lastSpawnCount = spawnCount;

		const EmitterData emitterData = BuildEmitterData(definition, worldOrigin, static_cast<uint32_t>(emitterIndex), definition.slotBase, spawnCount);
		if (isRibbon || isMesh) {
			try { emitterCB->Update(emitterData); }
			catch (...) {
				if (isMesh) meshRuntime->states->Invalidate("Mesh main-emitter upload failed");
				else { InvalidateRibbon(false); RibbonProduction::Unbind(context); }
				continue;
			}
		} else {
			emitterCB->Update(emitterData);
		}
		// What was actually uploaded for this emitter, next to the origin it was built from. The
		// block deliberately carries the PREVIOUS origin (section 4.2), so printing both turns
		// "the source moved" and "the emitter teleported" into one line each instead of two
		// frames to compare by eye. Logged before previousWorldPosition advances, so the value
		// printed is the one the block above actually carries
		// (docs/particle-emission-pool.md section 17.4).
		if (diagnosticFrame)
			logger::info("[GPU Particles] DIAGE emitter={} file='{}' name='{}' position=({:.2f},{:.2f},{:.2f}) prevPosition=({:.2f},{:.2f},{:.2f}) spawnCount={} travel={:.2f} quota={}",
				emitterIndex, definition.fileName, definition.name,
				emitterData.position.x, emitterData.position.y, emitterData.position.z,
				emitterData.prevPosition.x, emitterData.prevPosition.y, emitterData.prevPosition.z,
				emitterData.spawnCount, travelDistance, quota);

		// Attached node, on the same 1-in-30 frames: its name, type, live world position and the
		// distance to the origin the draw just used. delta is the whole point of the attachment
		// test, and printing it here means the log carries the answer without the panel.
		if (diagnosticFrame && definition.attachNode) {
			const RE::NiPoint3 nodeWorld = definition.attachNode->world.translate;
			const float3 nodePosition(nodeWorld.x, nodeWorld.y, nodeWorld.z);
			const auto* nodeRtti = definition.attachNode->GetRTTI();
			logger::info("[GPU Particles] DIAGA emitter={} file='{}' source={} node='{}' <{}> world=({:.2f}, {:.2f}, {:.2f}) origin=({:.2f}, {:.2f}, {:.2f}) delta={:.4f} rotate={}",
				emitterIndex, definition.fileName, NodeSourceName(definition.attachSource),
				definition.attachNode->name.c_str(),
				(nodeRtti && nodeRtti->GetName()) ? nodeRtti->GetName() : "NiAVObject",
				nodePosition.x, nodePosition.y, nodePosition.z,
				worldOrigin.x, worldOrigin.y, worldOrigin.z,
				(worldOrigin - nodePosition).Length(), definition.attachRotateDirection);
		}
		definition.previousWorldPosition = worldOrigin;

		// Pass 1a: hand this frame's spawns to the pool. Skipped when nothing is due, which
		// is the common case for an emitter whose spawn rate is below one particle per frame.
		bool boundMeshEmission = false;
		if (spawnCount > 0) {
			profiler->BeginPass("GPUParticles::Emit");

			context->CSSetShader(updateMesh ? meshRuntime->states->EmitShader() : updateRibbon ? ribbonRuntime.emit.get() : updateCross ? crossEmitCS.get() : emitCS.get(), nullptr, 0);

			// Slots 0-2 match the declarations in EmitCS.hlsl: the particles, then the
			// freelist and its per emitter stack pointers.
			ID3D11UnorderedAccessView* emitViews[] = { particleBuffer->uav.get(), deadListBuffer->uav.get(), deadCountBuffer->uav.get() };
			context->CSSetUnorderedAccessViews(0, 3, emitViews, nullptr);
			if (updateMesh && !meshRuntime->states->BindEmitter(context, static_cast<uint32_t>(emitterIndex), meshMainGeneration, updateTiming.frameIndex)) { profiler->EndPass(); continue; }

			ID3D11Buffer* emitConstantBuffers[] = { emitterCB->CB(), perFrameCB->CB() };
			context->CSSetConstantBuffers(0, 2, emitConstantBuffers);
			ID3D11Buffer* nativeVelocityConstants = nullptr;
			const auto velocity = native.InheritedVelocity(source, definition.sourceVelocityScale);
			if (velocity != GPUParticlesNativeInputs::Velocity{}) {
				try {
					if (!nativeBirthVelocityAttempted) {
						nativeBirthVelocityAttempted = true;
						nativeBirthVelocityBuffer = std::make_unique<ConstantBuffer>(ConstantBufferDesc<float4>(), "GPUParticles::NativeBirthVelocity");
					}
					if (nativeBirthVelocityBuffer) {
						nativeBirthVelocityBuffer->Update(float4(velocity.x, velocity.y, velocity.z, 1.0f));
						nativeVelocityConstants = nativeBirthVelocityBuffer->CB();
					}
				} catch (const std::exception& error) {
					nativeBirthVelocityBuffer.reset();
					logger::warn("[GPU Particles] Native birth velocity disabled until device setup ({})", error.what());
				}
			}
			context->CSSetConstantBuffers(7, 1, &nativeVelocityConstants);

			// Point cloud shape input: EmitCS.hlsl reads the selected emitter's cloud at
			// t0. Every emitter binds its own buffer (null for the analytic shapes), so
			// there is no shared cloud index and no "first emitter" fallback anywhere.
			ID3D11ShaderResourceView* cloudViews[] = { definition.shape.pointCloud ? definition.shape.pointCloud->srv.get() : nullptr };
			context->CSSetShaderResources(0, 1, cloudViews);

			if (definition.shape.type == ShapeType::Mesh) {
				if (definition.shape.meshSource == MeshShapeSource::Scene) {
					std::shared_ptr<GPUParticlesMeshEmission::Surface> sceneSurface;
					DirectX::XMFLOAT4X4 sceneTransform{};
					bool sceneApplyTransform = false;
					if (meshSceneCapture.ResolveForEmit(static_cast<uint32_t>(emitterIndex), sceneSurface, sceneTransform, sceneApplyTransform) && sceneSurface) {
						if (definition.shape.meshNormalSmooth > 0.0f &&
							(!sceneSurface->hasSmoothField || std::abs(sceneSurface->builtSmoothRadius - definition.shape.meshNormalSmoothRadius) > 1e-3f)) {
							meshEmission.ComputeSmoothNormals(globals::d3d::device, context, *sceneSurface, definition.shape.meshNormalSmoothRadius);
						}
						boundMeshEmission = meshEmission.BindForEmit(
							globals::d3d::device, context, *sceneSurface, sceneTransform, definition.shape.meshUseSurfaceNormal, sceneApplyTransform, definition.shape.meshNormalSmooth, definition.shape.meshNormalSmoothRadius);
					}
				} else if (emitterIndex < meshEmissionSurfaces.size()) {
					const auto& meshSurface = meshEmissionSurfaces[emitterIndex];
					if (meshSurface && meshRuntime && meshSurface->generation == meshRuntime->generation) {
						if (definition.shape.meshNormalSmooth > 0.0f &&
							(!meshSurface->hasSmoothField || std::abs(meshSurface->builtSmoothRadius - definition.shape.meshNormalSmoothRadius) > 1e-3f)) {
							meshEmission.ComputeSmoothNormals(globals::d3d::device, context, *meshSurface, definition.shape.meshNormalSmoothRadius);
						}
						float3 axis = definition.direction;
						const float axisLenSq = axis.x * axis.x + axis.y * axis.y + axis.z * axis.z;
						if (axisLenSq > 1e-12f) {
							const float inv = 1.0f / std::sqrt(axisLenSq);
							axis = float3(axis.x * inv, axis.y * inv, axis.z * inv);
						} else {
							axis = float3(0.0f, 0.0f, 1.0f);
						}
						float3 tangent(1.0f, 0.0f, 0.0f), bitangent(0.0f, 1.0f, 0.0f);
						if (std::abs(axis.z) > 0.999f) {
							bitangent = axis.z > 0.0f ? float3(0.0f, 1.0f, 0.0f) : float3(0.0f, -1.0f, 0.0f);
						} else {
							const float3 rawT(-axis.y, axis.x, 0.0f);
							const float tInv = 1.0f / std::sqrt(rawT.x * rawT.x + rawT.y * rawT.y);
							tangent = float3(rawT.x * tInv, rawT.y * tInv, 0.0f);
							bitangent = float3(
								axis.y * tangent.z - axis.z * tangent.y,
								axis.z * tangent.x - axis.x * tangent.z,
								axis.x * tangent.y - axis.y * tangent.x);
						}
						const float3 sc = definition.shape.scale;
						DirectX::XMFLOAT4X4 meshTransform{
							tangent.x * sc.x, bitangent.x * sc.y, axis.x * sc.z, worldOrigin.x,
							tangent.y * sc.x, bitangent.y * sc.y, axis.y * sc.z, worldOrigin.y,
							tangent.z * sc.x, bitangent.z * sc.y, axis.z * sc.z, worldOrigin.z,
							0.0f,             0.0f,               0.0f,          1.0f
						};
						boundMeshEmission = meshEmission.BindForEmit(
							globals::d3d::device, context, *meshSurface, meshTransform, definition.shape.meshUseSurfaceNormal, true, definition.shape.meshNormalSmooth, definition.shape.meshNormalSmoothRadius);
					}
				}
			}

			// EmitCS.hlsl keeps the spawn position in absolute world space and reads no
			// FrameBuffer state, so it needs no register(b12) binding here. The camera
			// relative conversion belongs to the consumers instead: RenderVS.hlsl binds b12
			// itself before the draw.

			// One thread per particle this frame, so the dispatch comes straight from the
			// count the CPU published in EmitterData.
			context->Dispatch((spawnCount + kThreadGroupSize - 1) / kThreadGroupSize, 1, 1);

			if (boundMeshEmission)
				meshEmission.UnbindForEmit(context);

			ID3D11UnorderedAccessView* nullEmitViews[] = { nullptr, nullptr, nullptr };
			context->CSSetUnorderedAccessViews(0, 3, nullEmitViews, nullptr);
			ID3D11ShaderResourceView* nullCloudViews[] = { nullptr };
			context->CSSetShaderResources(0, 1, nullCloudViews);
			ID3D11Buffer* nullEmitConstantBuffers[] = { nullptr };
			context->CSSetConstantBuffers(0, 1, nullEmitConstantBuffers);
			context->CSSetShader(nullptr, nullptr, 0);

			profiler->EndPass();
		}

		// Pass 1b: advance every slot of this emitter's range. Nothing but the emitter
		// parameters left the CPU, so this pass costs the same whether it drives sixteen
		// particles or sixteen thousand.
		{
			profiler->BeginPass("GPUParticles::Simulate");

			context->CSSetShader(updateMesh ? meshRuntime->states->SimShader() : updateCross ? crossSimulateCS.get() : simulateCS.get(), nullptr, 0);

			// The same three slots as the emission pass: the simulation pushes retired slots
			// back onto the freelist and never pops from it.
			ID3D11UnorderedAccessView* unorderedAccessViews[] = { particleBuffer->uav.get(), deadListBuffer->uav.get(), deadCountBuffer->uav.get() };
			context->CSSetUnorderedAccessViews(0, 3, unorderedAccessViews, nullptr);
			if (updateMesh && !meshRuntime->states->BindEmitter(context, static_cast<uint32_t>(emitterIndex), meshMainGeneration, updateTiming.frameIndex)) { profiler->EndPass(); continue; }

			ID3D11Buffer* constantBuffers[] = { emitterCB->CB(), perFrameCB->CB() };
			context->CSSetConstantBuffers(0, 2, constantBuffers);

			context->Dispatch((quota + kThreadGroupSize - 1) / kThreadGroupSize, 1, 1);

			// Unbind before the draw, so that the buffer is not still bound as an output
			// while the vertex shader reads it as an input.
			ID3D11UnorderedAccessView* nullViews[] = { nullptr, nullptr, nullptr };
			context->CSSetUnorderedAccessViews(0, 3, nullViews, nullptr);
			ID3D11Buffer* nullBuffers[] = { nullptr, nullptr };
			context->CSSetConstantBuffers(0, 2, nullBuffers);
			context->CSSetShader(nullptr, nullptr, 0);

			profiler->EndPass();
		}
		if (updateRibbon)
			FinishRibbonChain(definition);
		if (updateCross) {
			ID3D11UnorderedAccessView* emptyOutput = nullptr;
			ID3D11Buffer* emptyConstant = nullptr;
			context->CSSetUnorderedAccessViews(3, 1, &emptyOutput, nullptr);
			context->CSSetConstantBuffers(2, 1, &emptyConstant);
		}
	}
	if (tier1ContactSlots != 0)
		AdvanceDynamicContactInstances(deltaTime);
	if (TotalContactSlots() != 0)
		FinishNativeContactFrame();
}

void GPUParticles::InvalidateTransmittance()
{
	transmittance.capture.Invalidate("explicit reload/reset/input invalidation");
	transmittanceConsumer.Invalidate(globals::d3d::context);
	transmittance.Invalidate();
	transmittanceHistory.status = !settings.DirectionalTransmittance && transmittanceMode == GPUParticlesTransmittance::Mode::Off ?
		GPUParticlesTransmittance::SubmissionStatus::Off : GPUParticlesTransmittance::SubmissionStatus::Invalidated;
}

void GPUParticles::ResetTransmittance()
{
	InvalidateTransmittance();
	transmittanceConsumer.Reset(globals::d3d::context);
	transmittanceDiagnostic.Reset();
	transmittance.Reset(globals::d3d::context);
}

void GPUParticles::ClearTransmittanceShaders()
{
	InvalidateTransmittance();
	transmittanceConsumer.Reset(globals::d3d::context);
	transmittanceDiagnostic.Reset();
	transmittance.ClearShaders();
}

void GPUParticles::RequestTransmittance(GPUParticlesTransmittance::Mode mode)
{
	if (uint32_t(mode) > uint32_t(GPUParticlesTransmittance::Mode::Transmittance)) mode = GPUParticlesTransmittance::Mode::Off;
	const bool wasOff = transmittanceMode == GPUParticlesTransmittance::Mode::Off;
	transmittanceMode = mode;
	if (mode == GPUParticlesTransmittance::Mode::Off && !settings.DirectionalTransmittance)
		InvalidateTransmittance();
	else if (wasOff)
		transmittanceHistory.status = GPUParticlesTransmittance::SubmissionStatus::Waiting;
}

bool GPUParticles::BuildTransmittanceInput(GPUParticlesTransmittance::Input& result, bool includeMetadata) const
{
	result = {};
	if (!globals::state) return false;
	const auto frame = globals::state->frameCount;
	FrameState particles;
	PhysicalInputs physical;
	Deferred::ShadowMatrixSnapshot shadow;
	if (!QueryPhysicalFrame(frame, particles) || !QueryPhysicalInputs(frame, physical) ||
		!Deferred::GetSingleton()->QueryShadowMatrices(frame, shadow) || !globals::game::smState) return false;
	auto* node = globals::game::smState->shadowSceneNode[0];
	if (!node || !node->GetRuntimeData().sunLight) return false;
	auto* directional = skyrim_cast<RE::NiDirectionalLight*>(node->GetRuntimeData().sunLight->light.get());
	if (!directional) return false;
	const auto& travel = directional->GetWorldDirection();
	if (!std::isfinite(travel.x) || !std::isfinite(travel.y) || !std::isfinite(travel.z)) return false;
	auto& identity = result.identity;
	identity.frame = frame; identity.slots = particles.slotCount; identity.emitters = physical.emitterCount;
	identity.particle = particles.generation; identity.material = physical.materialGeneration; identity.assets = physical.assets.generation;
	identity.metadataCount = physical.assets.count; identity.textureColor = physical.useTextureColor;
	identity.views = { particles.particles.get(), physical.materials.get(), physical.assets.metadata.Get(), physical.assets.density.Get(),
		physical.preparedTextures.get(), physical.materialTextures[0].get(), physical.materialTextures[1].get(),
		physical.materialTextures[2].get(), physical.materialTextures[3].get() };
	auto& light = result.light;
	static_assert(sizeof(light.projection) == sizeof(shadow.data.ShadowProj));
	std::memcpy(light.projection, shadow.data.ShadowProj, sizeof(light.projection));
	std::memcpy(light.inverse, shadow.data.InvShadowProj, sizeof(light.inverse));
	light.frame = shadow.frame; light.generation = shadow.generation; light.sun = shadow.sun;
	light.directional = directional; light.travel = { travel.x, travel.y, travel.z };
	if (!includeMetadata || !identity.metadataCount) return true;
	std::vector<GPUParticlesVolume::Assets::Request> requests;
	for (uint32_t index = 0; index < emitters.size(); ++index) {
		const auto& definition = emitters[index];
		if (definition.volume && definition.quota > 0) {
			requests.push_back({ definition.volumeAsset, index, definition.slotBase, definition.quota, EmitterOccluded(definition) });
			if (!definition.castShadows) result.disabledVolumeEmitters.push_back(index);
		}
	}
	result.metadata = volumeRenderer.assets.Describe(requests);
	return result.metadata.size() == identity.metadataCount;
}

void GPUParticles::BuildTransmittanceSurfaceDraws(GPUParticlesTransmittance::Input& input)
{
	using namespace GPUParticlesTransmittance;
	static_assert(sizeof(EmitterData) == sizeof(SurfaceDraw::emitter));
	RibbonFrameState ribbon;
	const bool ribbonReady = QueryRibbonFrameState(input.identity.frame, ribbon);
	std::optional<bool> crossUploaded;
	auto appendSurfaceDraw = [&](const EmitterDefinition& emitter, uint32_t emitterId, uint32_t slotBase, uint32_t quota, uint32_t ribbonDense, uint32_t meshPresetIdx) {
		if (emitter.volume || emitter.additivity >= 0.999f || GPUParticlesShadows::Classify(emitter.castShadows, emitter.volume,
			emitter.renderMode == RenderMode::Mesh, emitter.blendMode == BlendMode::Opaque) != GPUParticlesShadows::Route::Transmittance ||
			(emitter.material.opticalDepth <= 0 && emitter.materialTextureIndices[2] == kNoTexture))
			return;
		SurfaceDraw draw{};
		draw.views[0] = input.identity.views[0];
		uint64_t instances = quota;
		uint32_t flags = 0;
		switch (emitter.renderMode) {
		case RenderMode::Volume:
			return;
		case RenderMode::Billboard:
			draw.kind = SurfaceKind::Billboard;
			break;
		case RenderMode::CrossBillboard:
			if (!quota || !emitter.cross.planeCount || !CrossReady()) return;
			if (!crossUploaded) crossUploaded = UploadCrossSnapshot(false);
			if (!*crossUploaded) return;
			draw.kind = SurfaceKind::Cross;
			draw.geometry = { emitter.cross.planeCount, quota, crossResourceGeneration, 0 };
			draw.views[4] = crossEmitterBuffer->srv.get();
			draw.views[5] = crossStateBuffer->srv.get();
			instances *= emitter.cross.planeCount;
			break;
		case RenderMode::Ribbon: {
			if (!ribbonReady || ribbonDense >= ribbonRuntime.flows.size()) return;
			const auto& data = ribbonRuntime.flows[ribbonDense].data;
			if ((data.publication.w & 1u) == 0 || data.render.w != emitterId) return;
			instances = uint64_t(data.ranges.y) * data.render.z;
			if (!instances || instances > UINT32_MAX) return;
			draw.kind = SurfaceKind::Ribbon;
			draw.geometry = { static_cast<uint32_t>(instances), 1u,
				static_cast<uint32_t>(ribbon.resourceGeneration), static_cast<uint32_t>(ribbon.resourceGeneration >> 32) };
			draw.ribbonPublication = { data.publication.x, data.publication.y, data.publication.z, data.publication.w & ~2u };
			draw.views[6] = ribbon.endpoints.get();
			draw.views[7] = ribbon.segments.get();
			draw.views[8] = ribbon.emitters.get();
			if (data.uvMode == 1u) flags |= 2u;
			break;
		}
		case RenderMode::Mesh: {
			if (!MeshReady(meshPresetIdx)) return;
			const auto& mesh = *meshRuntime;
			if (meshPresetIdx >= mesh.drawRows.size() || emitterId >= mesh.frameMetadata.size() ||
				!mesh.vertices || !mesh.triangles || !mesh.draws) return;
			const auto& row = mesh.drawRows[meshPresetIdx];
			const auto& publication = mesh.frameMetadata[emitterId].publication;
			if (row.w != 1 || !row.y) return;
			instances *= row.y;
			if (instances > mesh.limits.trianglesPerGroup || instances > GPUParticlesMesh::Geometry::MaximumBufferElements) return;
			draw.kind = SurfaceKind::Mesh;
			draw.constants.meshPublication = { publication.x, publication.y, publication.z, publication.w };
			draw.views[11] = mesh.vertices->srv.get();
			draw.views[12] = mesh.triangles->srv.get();
			draw.views[13] = mesh.states->MetaSRV();
			draw.views[14] = mesh.states->StateSRV();
			draw.views[15] = mesh.draws->srv.get();
			if (meshShadowOpticalDepthArray)
				draw.opticalDepthOverride = meshShadowOpticalDepthArray->srv.get();
			break;
		}
		}
		if (!instances || instances > UINT32_MAX) return;
		auto data = BuildEmitterData(emitter, emitter.previousWorldPosition, emitterId, slotBase, 0);
		data.maxParticles = quota;
		std::memcpy(draw.emitter.data(), &data, sizeof(data));
		draw.constants.control = { emitterId, flags, static_cast<uint32_t>(instances), 0 };
		input.surfaces.push_back(std::move(draw));
	};
	for (uint32_t index = 0; index < emitters.size(); ++index) {
		const auto& emitter = emitters[index];
		appendSurfaceDraw(emitter, index, emitter.slotBase, emitter.quota, emitter.ribbonDense, index);
	}
	for (const auto& p : dynamicRenderParticipants) {
		const bool isHistoryRibbon = (p.renderMode == static_cast<uint32_t>(RenderMode::Ribbon)) &&
			ribbonReady && p.ribbonDense < ribbonRuntime.flows.size() &&
			ribbonRuntime.flows[p.ribbonDense].data.mode.x == 0u && p.ribbonEntries > 0u;
		if ((!isHistoryRibbon && (p.quota == 0 || p.slotBase == UINT32_MAX)) || p.presetEmitterIndex >= emitters.size())
			continue;
		appendSurfaceDraw(emitters[p.presetEmitterIndex], p.globalInstanceId, p.slotBase, p.quota, p.ribbonDense, p.presetEmitterIndex);
	}
}

GPUParticlesTransmittance::Field GPUParticles::QueryTransmittance(uint32_t frame) const
{
	if ((!settings.DirectionalTransmittance && transmittanceMode == GPUParticlesTransmittance::Mode::Off) || !globals::state || frame != globals::state->frameCount) return {};
	try {
		GPUParticlesTransmittance::Input input;
		if (!BuildTransmittanceInput(input, false)) return {};
		return transmittance.Query(input.identity, input.light);
	} catch (...) { return {}; }
}

void GPUParticles::BindTransmittanceForScene()
{
	const bool enabled = settings.DirectionalTransmittance && loaded && settings.Enabled &&
		globals::shaderCache && globals::shaderCache->IsEnabled() && globals::state &&
		!globals::state->IsFullScreenMenuOpen() && !Util::IsInterior() &&
		(!globals::game::sky || !globals::game::sky->flags.any(RE::Sky::Flags::kHideSky));
	const auto field = enabled && globals::state ? QueryTransmittance(globals::state->frameCount) : GPUParticlesTransmittance::Field{};
	transmittanceConsumer.Bind(globals::d3d::device, globals::d3d::context, enabled, field);
}

bool GPUParticles::HasConfiguredTransmittanceCasters() const noexcept
{
	if (!loaded || !settings.Enabled) return false;
	for (const auto& emitter : emitters) {
		if (GPUParticlesShadows::Classify(emitter.castShadows, emitter.volume, emitter.renderMode == RenderMode::Mesh,
			emitter.blendMode == BlendMode::Opaque) != GPUParticlesShadows::Route::Transmittance)
			continue;
		if (emitter.volume) {
			if (emitter.quota > 0) return true;
		} else if (emitter.additivity < 0.999f && (emitter.quota > 0 || emitter.renderMode == RenderMode::Ribbon) &&
			(emitter.material.opticalDepth > 0 || emitter.materialTextureIndices[2] != kNoTexture)) {
			return true;
		}
	}
	return false;
}

void GPUParticles::ProduceTransmittance()
{
	using namespace GPUParticlesTransmittance;
	// Detach consumer slots before producer guards can capture an obsolete prefix.
	transmittanceConsumer.Invalidate(globals::d3d::context);
	transmittance.Invalidate();
	if (!settings.DirectionalTransmittance && transmittanceMode == Mode::Off) { transmittanceHistory.status = SubmissionStatus::Off; return; }
	TracyD3D11Zone(globals::state->tracyCtx, "GPUParticles::Transmittance");
	auto& attempt = transmittanceHistory.attempt;
	attempt = {};
	attempt.exists = true;
	attempt.frame = globals::state ? globals::state->frameCount : 0;
	attempt.configuration = transmittanceConfiguration;
	if (!HasConfiguredTransmittanceCasters()) {
		transmittanceHistory.status = attempt.status = SubmissionStatus::NoEligibleCasters;
		return;
	}
	transmittanceHistory.status = attempt.status = SubmissionStatus::InputsUnavailable;
	try {
		Input input;
		if (!BuildTransmittanceInput(input)) return;
		BuildTransmittanceSurfaceDraws(input);
		if (input.surfaces.empty() && std::none_of(input.metadata.begin(), input.metadata.end(), [&](const auto& data) {
			return !std::binary_search(input.disabledVolumeEmitters.begin(), input.disabledVolumeEmitters.end(), data.slots.z);
		})) {
			transmittanceHistory.status = attempt.status = SubmissionStatus::NoEligibleCasters;
			return;
		}
		attempt.particle = input.identity.particle; attempt.material = input.identity.material; attempt.assets = input.identity.assets;
		attempt.light = input.light.generation;
		transmittanceHistory.status = attempt.status = SubmissionStatus::Failed;
		if (!transmittance.Produce(globals::d3d::device, globals::d3d::context, input, transmittanceConfiguration, [&]() {
			Input current;
			return BuildTransmittanceInput(current, false) && current.identity == input.identity && SameLight(current.light, input.light);
		})) return;
		const auto field = QueryTransmittance(attempt.frame);
		if (!field) { transmittance.Invalidate(); return; }
		attempt.output = field.outputGeneration;
		attempt.status = SubmissionStatus::Submitted;
		transmittanceHistory.success = attempt;
		transmittanceHistory.status = SubmissionStatus::Submitted;
	} catch (...) {
		transmittanceHistory.status = attempt.status = SubmissionStatus::Failed;
		transmittance.Invalidate();
	}
}

void GPUParticles::DrawTransmittanceSettings()
{
	using namespace GPUParticlesTransmittance;
	if (ImGui::Checkbox(T(TKEY("directional_transmittance"), "Directional Transmittance Shadows"), &settings.DirectionalTransmittance)) InvalidateTransmittance();
	if (auto _tt = Util::HoverTooltipWrapper()) {
		ImGui::Text("%s", T(TKEY("directional_transmittance_tooltip"), "Projects directional transmittance shadows from eligible emitters and volumes onto scene surfaces and particles."));
	}
}

void GPUParticles::DrawTransmittanceDiagnostics()
{
	using namespace GPUParticlesTransmittance;
	if (meshSunShadow) {
		const auto& sun = meshSunShadow->receipt;
		ImGui::TextWrapped(T(TKEY("mesh_sun_shadow_receipt"), "Mesh sun depth (last CPU frame %u): cascade calls %u, matching/fresh/submitted masks 0x%x/0x%x/0x%x, draws %u; last target %ux%u, mip %u, slice %u."),
			sun.frame, sun.cascades, sun.matched, sun.cleared, sun.submitted, sun.draws, sun.width, sun.height, sun.mip, sun.slice);
		if (sun.maskObserved) ImGui::TextWrapped(T(TKEY("mesh_sun_shadow_source"), "Native mask bindings: directly matched cascades 0x%x (copies are not counted)."), sun.directlyBound);
	}
	if (ImGui::Button(T(TKEY("mesh_sun_probe_sample"), "Sample Mesh sun shadow once"))) {
		if (!meshSunShadow) meshSunShadow = std::make_shared<GPUParticlesSunShadow::Runtime>();
		meshSunShadow->capture.Request(globals::state ? globals::state->frameCount : 0);
	}
	ImGui::SameLine();
	if (ImGui::Button(T(TKEY("mesh_sun_probe_copy"), "Copy Mesh sun shadow report"))) {
		const std::string report = meshSunShadow ? meshSunShadow->capture.Report() :
			"GPUParticles 1-25-2 MESH-SUN-PROBE\nstatus=Idle\n";
		ImGui::SetClipboardText(report.c_str());
	}
	ImGui::Text(T(TKEY("mesh_sun_probe_status"), "Mesh sun shadow probe: %s"),
		meshSunShadow ? GPUParticlesSunShadow::Capture::StatusName(meshSunShadow->capture.GetStatus()) : "Idle");
	if (!ImGui::TreeNode(T(TKEY("transmittance_heading"), "Transmittance Production Diagnostics"))) return;
	static_assert(sizeof(Capture::Particle) == sizeof(ParticleData) && offsetof(Capture::Particle, emitter) == offsetof(ParticleData, emitterIndex));
	static_assert(sizeof(Capture::Material) == sizeof(EmitterRenderData) && offsetof(Capture::Material, parameters) == offsetof(EmitterRenderData, materialParams));
	if (ImGui::Button(T(TKEY("transmittance_capture_once"), "Sample once (temporary L4 capture)")))
		transmittance.capture.Request(globals::state ? globals::state->frameCount : 0);
	ImGui::SameLine();
	if (ImGui::Button(T(TKEY("transmittance_capture_copy"), "Copy capture report")))
		ImGui::SetClipboardText(transmittance.capture.Report().c_str());
	ImGui::TextWrapped(T(TKEY("transmittance_capture_help"), "One request at a time. Sample once, allow a few frames, then copy the report. Pending/NotReady/Timeout/Error are not empty fields. Historical evidence is not current GPU readiness; reload/reset invalidates it. Limits: 8 batches, 64 layers per cascade, 512x512; at most 8 input slots. Density, R32 calibration and paired PS replay have independent completion states and never reclassify the observed production field. Replay supports one active volume without inherited predication; its diagnostic variant is not an instruction trace of the original shader."));
	const char* captureStates[]{ T(TKEY("capture_idle"), "Idle"), T(TKEY("capture_pending"), "Pending"), T(TKEY("capture_not_ready"), "NotReady"),
		T(TKEY("capture_timeout"), "Timeout"), T(TKEY("capture_error"), "Error"), T(TKEY("capture_invalidated"), "Invalidated"),
		T(TKEY("capture_unsupported"), "Unsupported"), T(TKEY("capture_empty"), "CompletedEmpty"), T(TKEY("capture_nonzero"), "CompletedNonzero") };
	ImGui::Text(T(TKEY("transmittance_capture_status"), "Capture status: %s (L4CAP-20261109d)"), captureStates[uint32_t(transmittance.capture.GetStatus())]);
	const char* modes[]{ T(TKEY("transmittance_off"), "Off"), T(TKEY("transmittance_delta"), "Delta tau"),
		T(TKEY("transmittance_prefix"), "Cumulative tau"), T(TKEY("transmittance_t"), "Transmittance T") };
	int mode = int(transmittanceMode);
	if (ImGui::Combo(T(TKEY("transmittance_mode"), "Session diagnostic mode"), &mode, modes, 4)) RequestTransmittance(Mode(mode));
	if (transmittanceMode != Mode::Off) {
		const bool activeField = globals::state && static_cast<bool>(QueryTransmittance(globals::state->frameCount));
		const char* viewState = activeField ?
			T(TKEY("transmittance_diag_active"), "Active (L4 field available and drawn)") :
			(transmittanceHistory.status == SubmissionStatus::NoEligibleCasters || !HasConfiguredTransmittanceCasters()) ?
			T(TKEY("transmittance_diag_no_casters"), "Not replacing view: no eligible L4 casters this frame") :
			transmittanceHistory.status == SubmissionStatus::InputsUnavailable ?
			T(TKEY("transmittance_diag_inputs_missing"), "Not replacing view: eligible L4 casters waiting for Early/sunlight inputs") :
			T(TKEY("transmittance_diag_unavailable"), "Not replacing view: no current-frame L4 field published");
		ImGui::TextWrapped(T(TKEY("transmittance_diag_view_state"), "Diagnostic view: %s"), viewState);
	}
	const int lastLayer = transmittanceConfiguration.Bytes() ? int(transmittanceConfiguration.layers) - 1 : 0;
	ImGui::SliderInt(T(TKEY("transmittance_cascade"), "Light cascade"), &transmittanceCascade, 0, 1);
	ImGui::SliderInt(T(TKEY("transmittance_layer"), "Tau layer endpoint"), &transmittanceLayer, 0, lastLayer);
	ImGui::SliderFloat(T(TKEY("transmittance_receiver"), "Receiver light travel depth"), &transmittanceTravelDepth, 0, 1);
	transmittanceCascade = std::clamp(transmittanceCascade, 0, 1);
	transmittanceLayer = std::clamp(transmittanceLayer, 0, lastLayer);
	transmittanceTravelDepth = std::isfinite(transmittanceTravelDepth) ? std::clamp(transmittanceTravelDepth, 0.f, 1.f) : 1.f;
	const auto statusName = [](SubmissionStatus status) {
		switch (status) {
		case SubmissionStatus::Off: return T(TKEY("transmittance_off"), "Off");
		case SubmissionStatus::NoEligibleCasters: return T(TKEY("transmittance_no_casters"), "No eligible L4 casters this frame (Opaque Mesh uses native sun depth)");
		case SubmissionStatus::Submitted: return T(TKEY("transmittance_submitted"), "Last CPU submission succeeded (not current GPU readiness)");
		case SubmissionStatus::Invalidated: return T(TKEY("transmittance_invalidated"), "Historical submission invalidated by reload/reset/cache clear");
		case SubmissionStatus::InputsUnavailable: return T(TKEY("transmittance_inputs_missing"), "Eligible L4 casters present, Early physical/sunlight inputs unavailable");
		case SubmissionStatus::Failed: return T(TKEY("transmittance_failed"), "Production failed; check inputs or explicitly clear cache/rebuild resources");
		case SubmissionStatus::Waiting: break;
		}
		return T(TKEY("transmittance_waiting"), "Waiting for next Early submission");
	};
	ImGui::Text(T(TKEY("transmittance_status"), "Production status: %s"), statusName(transmittanceHistory.status));
	const auto show = [&](const char* label, const SubmissionFacts& facts) {
		if (!facts.exists) { ImGui::Text(T(TKEY("transmittance_no_facts"), "%s: no submission recorded"), label); return; }
		const auto age = globals::state ? globals::state->frameCount - facts.frame : 0;
		ImGui::Text(T(TKEY("transmittance_facts"), "%s: frame=%u age=%u; particle=%llu material=%llu assets=%llu light=%llu output=%llu; %ux%ux%u x2; status=%s"),
			label, facts.frame, age, static_cast<unsigned long long>(facts.particle), static_cast<unsigned long long>(facts.material),
			static_cast<unsigned long long>(facts.assets), static_cast<unsigned long long>(facts.light), static_cast<unsigned long long>(facts.output),
			facts.configuration.width, facts.configuration.height, facts.configuration.layers, statusName(facts.status));
	};
	show(T(TKEY("transmittance_last_success"), "Last successful CPU submission"), transmittanceHistory.success);
	show(T(TKEY("transmittance_last_attempt"), "Last CPU attempt"), transmittanceHistory.attempt);
	const auto bytes = transmittance.AllocatedBytes();
	const auto allocated = transmittance.AllocatedConfiguration();
	ImGui::Text(T(TKEY("transmittance_storage"), "Allocated field: %ux%ux%u x2 R32_FLOAT; logical texture bytes=%llu (includes cached Off storage)"),
		allocated ? allocated->width : 0, allocated ? allocated->height : 0, allocated ? allocated->layers : 0,
		static_cast<unsigned long long>(bytes));
	if (transmittanceDiagnostic.Failed()) ImGui::TextWrapped(T(TKEY("transmittance_diagnostic_failed"), "Diagnostic shader/resource/upload failure latched; clear shader cache or rebuild resources. Production remains independent."));
	ImGui::TextWrapped(T(TKEY("transmittance_mapping"), "Light-space replacement only. T is grayscale 0..1. Tau views use min(tau,80)/(1+min(tau,80)), not raw tau; Delta is the difference of complete prefixes. Receiver 0 is the light front, 1 the back, also for reversed Z."));
	ImGui::TextWrapped(T(TKEY("transmittance_boundary"), "CPU facts survive Present (normally age 1), not GPU completion or timing. Scene shadows are sunlight-only; diagnostics are independent. No automatic particle readback; the temporary one-shot requires a manual request. Profiler zones require a profiling build. Finite depth bins can smear thin fronts and separated media."));
	ImGui::TreePop();
}

void GPUParticles::DrawTransmittanceDiagnostic(ID3D11RenderTargetView* target)
{
	if (!globals::state || transmittanceMode == GPUParticlesTransmittance::Mode::Off) return;
	const auto field = QueryTransmittance(globals::state->frameCount);
	if (!field) return;
	GPUParticlesTransmittance::ConsumerBindings consumerBindings(globals::d3d::context, transmittanceConsumer,
		[](void* owner) { static_cast<GPUParticles*>(owner)->BindTransmittanceForScene(); }, this);
	BindTransmittanceForScene();
	TracyD3D11Zone(globals::state->tracyCtx, "GPUParticles::TransmittanceDiagnostic");
	const auto& captured = drawGate.Viewport();
	const D3D11_VIEWPORT viewport{ captured.x, captured.y, captured.width, captured.height, captured.minDepth, captured.maxDepth };
	transmittanceDiagnostic.Draw(globals::d3d::device, globals::d3d::context, target, field, transmittanceMode,
		uint32_t(transmittanceCascade), uint32_t(transmittanceLayer), transmittanceTravelDepth, viewport, &transmittance.capture);
}

void GPUParticles::Prepass()
{
	if (settings.EnableScreenSpaceBounce && settings.Enabled && (LegacyWantsPointLighting() || MeshWantsPointLighting()))
		globals::features::screenSpaceGI.RequestDiffuseGatherInputs(globals::state->frameCount);
}

void GPUParticles::InjectClusteredLights(
	ID3D11UnorderedAccessView* a_lightsUAV,
	ID3D11UnorderedAccessView* a_totalCountUAV,
	uint32_t a_cpuLightCount,
	uint32_t a_maxLights,
	const RE::NiPoint3& a_eyePosition,
	uint32_t a_frame,
	uint32_t& a_outMaxClusteredLights) noexcept
{
	a_outMaxClusteredLights = a_cpuLightCount;
	sceneLightInject.valid = false;
	if (!loaded || !settings.Enabled || !settings.EnableParticleSceneLighting || settings.MaxParticleSceneLights == 0)
		return;
	if (!a_lightsUAV || !a_totalCountUAV || a_cpuLightCount >= a_maxLights)
		return;
	if (!globals::d3d::device || !globals::d3d::context)
		return;

	FrameState frameState{};
	if (!QueryFrameState(a_frame, true, frameState) || !frameState.particles || frameState.slotCount == 0)
		return;

	try {
		std::vector<SceneLightEmitterEntry> entries;
		uint32_t totalWorkItems = 0;
		const uint32_t gpuBudget = std::min(settings.MaxParticleSceneLights, a_maxLights - a_cpuLightCount);
		if (gpuBudget == 0)
			return;

		const auto& effects11 = globals::features::effects11;
		auto appendLightEmitter = [&](const EmitterDefinition& emitter, uint32_t slotBase, uint32_t quota) {
			if (!emitter.sceneLight.emitLight || quota == 0 || slotBase >= frameState.slotCount)
				return;
			const uint32_t poolCount = std::min(quota, frameState.slotCount - slotBase);
			if (poolCount == 0)
				return;

			const uint32_t maxCount = std::clamp(emitter.sceneLight.maxCount, 1u, 256u);
			const uint32_t stride = emitter.sceneLight.stride > 0 ?
			                            emitter.sceneLight.stride :
			                            std::max(1u, (poolCount + maxCount - 1u) / maxCount);
			const uint32_t availableSteps = (poolCount + stride - 1u) / stride;
			const uint32_t workCount = std::min(maxCount, availableSteps);
			if (workCount == 0)
				return;

			SceneLightEmitterEntry entry{};
			entry.range = uint4(slotBase, poolCount, stride, totalWorkItems);
			const uint32_t flags = (emitter.sceneLight.useInverseSquare ? 1u : 0u) |
			                       (emitter.sceneLight.fadeInOut ? 2u : 0u) |
			                       (emitter.sceneLight.useColorCurve ? 4u : 0u);
			entry.countsAndFlags = uint4(workCount, flags, emitter.sceneLight.emitLightChannel & 0xFFu, 0u);

			const float emissiveScale = emitter.material.emissionStrength > 0.0f ? emitter.material.emissionStrength : 1.0f;
			const bool hasEmissiveColor = emitter.material.emissionColor[0] > 0.0f || emitter.material.emissionColor[1] > 0.0f || emitter.material.emissionColor[2] > 0.0f;
			float3 lightRgb{
				(hasEmissiveColor ? emitter.material.emissionColor[0] : 1.0f) * emissiveScale * emitter.sceneLight.colorTint.x,
				(hasEmissiveColor ? emitter.material.emissionColor[1] : 1.0f) * emissiveScale * emitter.sceneLight.colorTint.y,
				(hasEmissiveColor ? emitter.material.emissionColor[2] : 1.0f) * emissiveScale * emitter.sceneLight.colorTint.z
			};
			if (effects11.enableEffect)
				globals::features::effects11.OverridePointLightColor(lightRgb);
			entry.colorAndIntensity = float4(lightRgb.x, lightRgb.y, lightRgb.z, emitter.sceneLight.intensity);

			const float maxDistSq = emitter.sceneLight.maxDistance > 0.0f ?
			                            (emitter.sceneLight.maxDistance * emitter.sceneLight.maxDistance) :
			                            0.0f;
			constexpr float kIslScaledUnitsSq = 0.8f * 70.0f * 70.0f;
			const float sizeBias = emitter.sceneLight.sizeBiasOverride > 0.0f ?
			                           emitter.sceneLight.sizeBiasOverride :
			                           (kIslScaledUnitsSq * emitter.sceneLight.lightSize * emitter.sceneLight.lightSize * 0.5f);
			entry.radiusParams = float4(emitter.sceneLight.radius, emitter.sceneLight.radiusScale, maxDistSq, sizeBias);
			entry.falloffParams = float4(emitter.sceneLight.fadeZoneOverride, 100.0f, 0.0f, 0.0f);
			for (int k = 0; k < 4; ++k)
				entry.colorKeys[k] = emitter.colorKeys[k];
			entry.sizeKeys = float4(emitter.sizeKeys[0], emitter.sizeKeys[1], emitter.sizeKeys[2], emitter.sizeKeys[3]);

			entries.push_back(entry);
			totalWorkItems += workCount;
		};

		for (const auto& emitter : emitters) {
			appendLightEmitter(emitter, emitter.slotBase, emitter.quota);
		}
		for (const auto& participant : dynamicRenderParticipants) {
			if (participant.quota == 0 || participant.slotBase == UINT32_MAX || participant.presetEmitterIndex >= emitters.size())
				continue;
			appendLightEmitter(emitters[participant.presetEmitterIndex], participant.slotBase, participant.quota);
		}

		if (entries.empty() || totalWorkItems == 0)
			return;

		if (!sceneLightInject.shader) {
			if (sceneLightInject.compilationAttempted)
				return;
			sceneLightInject.compilationAttempted = true;
			sceneLightInject.shader.attach(static_cast<ID3D11ComputeShader*>(
				Util::CompileShader(L"Data\\Shaders\\GPUParticles\\LightInjectCS.hlsl", {}, "cs_5_0")));
			if (!sceneLightInject.shader)
				return;
		}

		if (!sceneLightInject.constants) {
			sceneLightInject.constants = std::make_unique<ConstantBuffer>(
				ConstantBufferDesc<SceneLightInjectCB>(), "GPUParticles::SceneLightInjectCB");
		}

		const uint32_t neededEntries = static_cast<uint32_t>(entries.size());
		if (!sceneLightInject.entries || sceneLightInject.entryCapacity < neededEntries) {
			const uint32_t newCap = std::max(neededEntries, 16u);
			D3D11_BUFFER_DESC desc{};
			desc.Usage = D3D11_USAGE_DYNAMIC;
			desc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
			desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
			desc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
			desc.StructureByteStride = sizeof(SceneLightEmitterEntry);
			desc.ByteWidth = sizeof(SceneLightEmitterEntry) * newCap;
			auto buf = eastl::make_unique<Buffer>(desc, nullptr, "GPUParticles::SceneLightEntries");
			D3D11_SHADER_RESOURCE_VIEW_DESC srvDesc{};
			srvDesc.Format = DXGI_FORMAT_UNKNOWN;
			srvDesc.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
			srvDesc.Buffer.FirstElement = 0;
			srvDesc.Buffer.NumElements = newCap;
			buf->CreateSRV(srvDesc);
			sceneLightInject.entries = std::move(buf);
			sceneLightInject.entryCapacity = newCap;
		}
		if (!sceneLightInject.owners) {
			D3D11_BUFFER_DESC ownerDesc{};
			ownerDesc.Usage = D3D11_USAGE_DEFAULT;
			ownerDesc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
			ownerDesc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
			ownerDesc.StructureByteStride = sizeof(uint32_t) * 4u;
			ownerDesc.ByteWidth = ownerDesc.StructureByteStride * LightLimitFix::MAX_LIGHTS;
			auto ownerBuf = eastl::make_unique<Buffer>(ownerDesc, nullptr, "GPUParticles::SceneLightOwners");
			D3D11_SHADER_RESOURCE_VIEW_DESC ownerSrv{};
			ownerSrv.Format = DXGI_FORMAT_UNKNOWN;
			ownerSrv.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
			ownerSrv.Buffer.FirstElement = 0;
			ownerSrv.Buffer.NumElements = LightLimitFix::MAX_LIGHTS;
			ownerBuf->CreateSRV(ownerSrv);
			D3D11_UNORDERED_ACCESS_VIEW_DESC ownerUav{};
			ownerUav.Format = DXGI_FORMAT_UNKNOWN;
			ownerUav.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
			ownerUav.Buffer.FirstElement = 0;
			ownerUav.Buffer.NumElements = LightLimitFix::MAX_LIGHTS;
			ownerBuf->CreateUAV(ownerUav);
			sceneLightInject.owners = std::move(ownerBuf);
		}

		auto context = globals::d3d::context;
		{
			D3D11_MAPPED_SUBRESOURCE mapped{};
			DX::ThrowIfFailed(context->Map(sceneLightInject.entries->resource.get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped));
			std::memcpy(mapped.pData, entries.data(), sizeof(SceneLightEmitterEntry) * neededEntries);
			context->Unmap(sceneLightInject.entries->resource.get(), 0);
		}

		static float& lightFadeStart = *reinterpret_cast<float*>(REL::RelocationID(527668, 414582).address());
		static float& lightFadeEnd = *reinterpret_cast<float*>(REL::RelocationID(527669, 414583).address());

		const uint32_t maxTotalLights = std::min(a_maxLights, a_cpuLightCount + gpuBudget);
		SceneLightInjectCB cb{};
		cb.eyePositionAndFadeStartSq = float4(a_eyePosition.x, a_eyePosition.y, a_eyePosition.z, lightFadeStart);
		cb.limits = uint4(a_cpuLightCount, maxTotalLights, neededEntries, totalWorkItems);

		bool hasFrustum = false;
		{
			const auto vp = globals::game::frameBufferCached.GetCameraViewProj();
			const float4 row0(vp._11, vp._12, vp._13, vp._14);
			const float4 row1(vp._21, vp._22, vp._23, vp._24);
			const float4 row2(vp._31, vp._32, vp._33, vp._34);
			const float4 row3(vp._41, vp._42, vp._43, vp._44);
			const float4 rawPlanes[6] = {
				float4(row3.x + row0.x, row3.y + row0.y, row3.z + row0.z, row3.w + row0.w),
				float4(row3.x - row0.x, row3.y - row0.y, row3.z - row0.z, row3.w - row0.w),
				float4(row3.x + row1.x, row3.y + row1.y, row3.z + row1.z, row3.w + row1.w),
				float4(row3.x - row1.x, row3.y - row1.y, row3.z - row1.z, row3.w - row1.w),
				row2,
				float4(row3.x - row2.x, row3.y - row2.y, row3.z - row2.z, row3.w - row2.w)
			};
			bool allValid = true;
			for (int p = 0; p < 6; ++p) {
				const float len = std::sqrt(rawPlanes[p].x * rawPlanes[p].x + rawPlanes[p].y * rawPlanes[p].y + rawPlanes[p].z * rawPlanes[p].z);
				if (!std::isfinite(len) || len <= 1e-6f || !std::isfinite(rawPlanes[p].w)) {
					allValid = false;
					break;
				}
				const float invLen = 1.0f / len;
				cb.frustumPlanes[p] = float4(rawPlanes[p].x * invLen, rawPlanes[p].y * invLen, rawPlanes[p].z * invLen, rawPlanes[p].w * invLen);
			}
			hasFrustum = allValid;
		}
		cb.fadeEndAndFlags = float4(lightFadeEnd, globals::features::inverseSquareLighting.loaded ? 1.0f : 0.0f, hasFrustum ? 1.0f : 0.0f, 0.0f);
		sceneLightInject.constants->Update(cb);

		ID3D11Buffer* cbs[] = { sceneLightInject.constants->CB() };
		ID3D11ShaderResourceView* srvs[] = { frameState.particles.get(), sceneLightInject.entries->srv.get() };
		ID3D11UnorderedAccessView* uavs[] = { a_lightsUAV, a_totalCountUAV, sceneLightInject.owners->uav.get() };

		context->CSSetShader(sceneLightInject.shader.get(), nullptr, 0);
		context->CSSetConstantBuffers(0, 1, cbs);
		context->CSSetShaderResources(0, 2, srvs);
		context->CSSetUnorderedAccessViews(0, 3, uavs, nullptr);

		const uint32_t groups = (totalWorkItems + 63u) / 64u;
		if (globals::profiler)
			globals::profiler->BeginPass("GPUParticles::LightInject");
		context->Dispatch(groups, 1, 1);
		if (globals::profiler)
			globals::profiler->EndPass();

		context->CSSetShader(nullptr, nullptr, 0);
		ID3D11Buffer* nullCB = nullptr;
		context->CSSetConstantBuffers(0, 1, &nullCB);
		ID3D11ShaderResourceView* nullSRVs[2]{};
		context->CSSetShaderResources(0, 2, nullSRVs);
		ID3D11UnorderedAccessView* nullUAVs[3]{};
		context->CSSetUnorderedAccessViews(0, 3, nullUAVs, nullptr);

		a_outMaxClusteredLights = maxTotalLights;
		sceneLightInject.lastFrame = a_frame;
		sceneLightInject.lastCpuBase = a_cpuLightCount;
		sceneLightInject.lastMaxTotal = maxTotalLights;
		sceneLightInject.valid = true;
	} catch (const std::exception& e) {
		logger::error("[GPU Particles] InjectClusteredLights failed ({}); continuing with CPU lights only", e.what());
		a_outMaxClusteredLights = a_cpuLightCount;
	} catch (...) {
		logger::error("[GPU Particles] InjectClusteredLights failed with unknown exception; continuing with CPU lights only");
		a_outMaxClusteredLights = a_cpuLightCount;
	}
}

void GPUParticles::EarlyPrepass()
{
	EnsureUpdatedForFrame(GPUParticlesFrame::Phase::Early);
	if (!globals::state) return;
	const uint32_t frame = globals::state->frameCount;
	if (earlyConsumersFrame == frame || !frameLifecycle.IsReady(frame, true)) return;
	earlyConsumersFrame = frame;
	// These inputs still belong to the original post-shadow boundary, even if
	// the native caster already stepped the core before Main_RenderShadowMaps.
	PreparePhysicalInputs();
	ProduceTransmittance();
	RunMeshSunShadowProducerAudit();
}

void GPUParticles::EnsureUpdatedForFrame(GPUParticlesFrame::Phase a_phase)
{
	auto* state = globals::state;
	if (!state)
		return;
	transmittance.capture.Poll(globals::d3d::context, state->frameCount);
	if (meshSunShadow) meshSunShadow->capture.Poll(globals::d3d::context, state->frameCount);
	if (!frameLifecycle.TryBegin(state->frameCount, a_phase))
		return;
	// Consume the GUI pulse once even if the late display entry rejects this frame.
	updatePanelVisible = globals::menu && globals::menu->IsEnabled && diagnosticsPanelVisible;
	diagnosticsPanelVisible = false;
	try {
		if (shaderCacheClearRequested.exchange(false, std::memory_order_acq_rel)) ApplyShaderCacheClear();
		if (TotalContactSlots() == 0 && nativeContact) RetireNativeContact();
		if (!loaded || !settings.Enabled || !globals::d3d::context || state->IsMainOrLoadingMenuOpen() || !RE::Main::WorldRootCamera()) {
			if (nativeContact && !nativeContactSuspended) InvalidateNativeContact(true);
			nativeContactSuspended = true;
			GPUParticlesNativeInputs::Inputs::Get().Invalidate();
			frameLifecycle.Fail();
			return;
		}
		nativeContactSuspended = false;
		if (!PrepareParticleUpdate()) {
			GPUParticlesNativeInputs::Inputs::Get().Invalidate();
			frameLifecycle.Fail();
			return;
		}
		const bool paused = globals::game::ui && globals::game::ui->GameIsPaused();
		if (paused) GPUParticlesNativeInputs::Inputs::Get().Invalidate();
		if (nativeContact) ObserveNativeContactPause(paused);
		const float simDt = paused ? 0.0f : (globals::game::deltaTime ? *globals::game::deltaTime : 0.0f);
		UpdateBinderForFrame(simDt, paused);
		float focusPosArr[3]{};
		const float* focusPosPtr = nullptr;
		if (auto* player = RE::PlayerCharacter::GetSingleton()) {
			const auto p = player->GetPosition();
			focusPosArr[0] = p.x;
			focusPosArr[1] = p.y;
			focusPosArr[2] = p.z;
			focusPosPtr = focusPosArr;
		}
		std::vector<GPUParticlesKernel::PendingSlabClear> pendingKernelClears;
		bool needKernelFullWipe = false;
		runtimeKernel.ConsumeAndAdvance(simDt, paused, pendingKernelClears, needKernelFullWipe, focusPosPtr);
		{
			const auto& ct = runtimeKernel.ContactTelemetry();
			if (ct.eventVersion != 0ull) {
				static uint64_t lastEventVer = 0ull;
				static uint32_t lastWarnFrame = UINT32_MAX;
				static std::string lastWarnPreset;
				const uint32_t curFrame = state->frameCount;
				if (ct.eventVersion != lastEventVer &&
					(ct.lastEventPreset != lastWarnPreset || lastWarnFrame == UINT32_MAX || curFrame - lastWarnFrame >= 300u)) {
					lastEventVer = ct.eventVersion;
					lastWarnFrame = curFrame;
					lastWarnPreset = ct.lastEventPreset;
					logger::warn(
						"[GPU Particles][Contact] Admission {}: preset='{}' need={} free={}/{} (CpuPick={} DrainOnly={} Downgraded={} Rejected={})",
						ct.lastEventReason ? ct.lastEventReason : "overflow",
						ct.lastEventPreset, ct.lastEventNeed, ct.lastEventAvail, ct.capacitySlots,
						ct.cpuActiveCount, ct.drainOnlyCount, ct.downgradedActiveCount, ct.rejectedTotal);
				}
			}
		}
		updateTiming = {};
		updateTiming.deltaTimeAndTime = float2(simDt, 0.0f);
		updateTiming.frameIndex = frameIndex++;
		perFrameCB->Update(updateTiming);
		PrepareMeshFrame();
		if (paused || sourcesWerePaused)
			SynchronizePausedSources();
		sourcesWerePaused = paused;
		{
			std::optional<GPUParticlesRibbon::ProducerBindings> ribbonBindings;
			if (ribbonRuntime.available) {
				ribbonBindings.emplace(globals::d3d::context, std::array<ID3D11Resource*, 9>{
					particleBuffer ? particleBuffer->resource.get() : nullptr,
					deadListBuffer ? deadListBuffer->resource.get() : nullptr,
					deadCountBuffer ? deadCountBuffer->resource.get() : nullptr,
					RibbonProduction::Resource(ribbonRuntime.slots), RibbonProduction::Resource(ribbonRuntime.streams),
					RibbonProduction::Resource(ribbonRuntime.receipts), RibbonProduction::Resource(ribbonRuntime.endpoints),
					RibbonProduction::Resource(ribbonRuntime.segments), RibbonProduction::Resource(ribbonRuntime.counters) });
				if (a_phase == GPUParticlesFrame::Phase::Early)
					AdvanceRibbonSources(updateTiming.deltaTimeAndTime.x, paused);
			}
			const bool revokePausedContact = paused && nativeContact && TotalContactSlots() != 0 &&
				(nativeContact->resetRanges || nativeContact->scene != GPUParticlesContact::CurrentScene() ||
					nativeContact->pool != frameLifecycle.Generation());
			const bool hasPendingKernelClear = needKernelFullWipe || !pendingKernelClears.empty();
			if ((!paused || revokePausedContact || hasPendingKernelClear) && particleBuffer && deadListBuffer && deadCountBuffer) {
				GPUParticlesFrame::UpdateBindings bindings(globals::d3d::context,
					{ particleBuffer->resource.get(), deadListBuffer->resource.get(), deadCountBuffer->resource.get(), crossStateBuffer ? crossStateBuffer->resource.get() : nullptr });
				PrepareAndRunDynamicBatchedUpdate(globals::d3d::context, simDt, paused, pendingKernelClears, needKernelFullWipe);
				if (paused) {
					if (revokePausedContact && !PrepareNativeContactFrame(0.0f, true)) throw std::runtime_error("paused native collision range cannot be revoked");
				} else {
					BuildCrossSnapshot();
					AdvanceParticles(updateTiming.deltaTimeAndTime.x);
				}
			}
			if (a_phase == GPUParticlesFrame::Phase::Early)
				PublishRibbonFrame(!paused);
		}
		// The output guard is gone before publishing the new generation.
		frameLifecycle.Publish(state->frameCount, !paused);
	} catch (const std::exception& e) {
		GPUParticlesNativeInputs::Inputs::Get().Invalidate();
		frameLifecycle.Fail();
		InvalidateRibbon(false);
		logger::error("[GPU Particles] Core update failed ({}); skipping consumers this frame", e.what());
	} catch (...) {
		GPUParticlesNativeInputs::Inputs::Get().Invalidate();
		frameLifecycle.Fail();
		InvalidateRibbon(false);
	}
}

void GPUParticles::OnSceneReset()
{
	OnBinderClear();
	runtimeKernel.OnSceneReset();
}

void GPUParticles::OnMainMenuOpened()
{
	OnBinderClear();
	runtimeKernel.OnMainMenuOpened();
}

void GPUParticles::ExecuteClearSlab(ID3D11DeviceContext* a_context, uint32_t a_slotBase, uint32_t a_quota, uint32_t a_deadCountIndex, bool a_resetDeadCount, uint32_t a_logicalQuota)
{
	if (!a_context || !clearSlabCS || !clearSlabCB || !particleBuffer || !deadListBuffer || !deadCountBuffer || a_quota == 0)
		return;
	ClearSlabData cbData{};
	cbData.slotBase = a_slotBase;
	cbData.quota = a_quota;
	cbData.deadCountIndex = a_deadCountIndex;
	if (!a_resetDeadCount) {
		cbData.resetDeadCount = 0u;
	} else if (a_logicalQuota > 0 && a_logicalQuota < a_quota) {
		cbData.resetDeadCount = 0x80000000u | (a_logicalQuota & 0x7FFFFFFFu);
	} else {
		cbData.resetDeadCount = 1u;
	}
	clearSlabCB->Update(cbData);

	ID3D11Buffer* cbs[1] = { clearSlabCB->CB() };
	ID3D11UnorderedAccessView* uavs[3] = { particleBuffer->uav.get(), deadListBuffer->uav.get(), deadCountBuffer->uav.get() };
	a_context->CSSetShader(clearSlabCS.get(), nullptr, 0);
	a_context->CSSetConstantBuffers(0, 1, cbs);
	a_context->CSSetUnorderedAccessViews(0, 3, uavs, nullptr);
	a_context->Dispatch((a_quota + kThreadGroupSize - 1u) / kThreadGroupSize, 1u, 1u);

	ID3D11UnorderedAccessView* nullUavs[3] = { nullptr, nullptr, nullptr };
	a_context->CSSetUnorderedAccessViews(0, 3, nullUavs, nullptr);
}

bool GPUParticles::QueryFrameState(uint32_t a_frame, bool a_requireEarly, FrameState& a_result) const
{
	a_result = {};
	if (!globals::state || !globals::d3d::context || a_frame != globals::state->frameCount || !loaded || !settings.Enabled ||
		globals::state->IsMainOrLoadingMenuOpen() || !RE::Main::WorldRootCamera() ||
		particlePoolRebuildPending || !particleBuffer || !particleBuffer->srv ||
		bufferCapacity != ComputeTotalSlots() || !frameLifecycle.IsReady(a_frame, a_requireEarly))
		return false;
	a_result.frame = a_frame;
	a_result.generation = frameLifecycle.Generation();
	a_result.phase = frameLifecycle.Source();
	a_result.advanced = frameLifecycle.Advanced();
	a_result.slotCount = updatedSlotCount;
	a_result.particles = particleBuffer->srv;
	return true;
}

void GPUParticles::Draw()
{
	volumeVisibilityAttempt = {};
	volumeVisibilityAttempt.valid = true;
	volumeVisibilityAttempt.frame = globals::state ? globals::state->frameCount : 0;
	// The panel's visibility snapshot belongs to the first core attempt, including frames with no
	// late draw. Display/readback consumes the same snapshot, not the pulse again.
	// Also check the menu live so closing it cannot trigger a diagnostic readback.
	EnsureUpdatedForFrame(GPUParticlesFrame::Phase::LateFallback);
	const bool panelVisible = updatePanelVisible && globals::menu && globals::menu->IsEnabled;

	// Runs after the deferred composite (see Deferred::DeferredPasses), so the main
	// render target already holds the shaded scene and the additive particles can be
	// layered straight on top of it.
	FrameState published;
	RibbonFrameState ribbonPublished;
	if (!globals::state || (!QueryFrameState(globals::state->frameCount, false, published) && !QueryRibbonFrameState(globals::state->frameCount, ribbonPublished)))
		return;
	ribbonConsumer.ready=false;
	auto context = globals::d3d::context;
	auto renderer = globals::game::renderer;
	if (!context || !renderer)
		return;

	// The render groups of this frame. They have to exist before the sort buffers are
	// sized, because the sort runs on a group rather than on an emitter.
	BuildRenderGroups();

	// The sort buffers are sized by the biggest render group, not by the pool: the
	// sort runs on one group at a time. A group holds the particles of the emitters
	// that share its draw, so the size is the sum of their quotas
	// (docs/design/depth-sorting.md). That size can change without the pool
	// size changing - two emitters trading their share of the capacity do exactly
	// that - so it is checked on its own, after the pool rebuild above has settled
	// the quotas.
	{
		uint32_t maxEntries = 0;
		for (const auto& group : renderGroups)
			maxEntries = std::max(maxEntries, group.totalEntries);
		// A live Ribbon consumer may have enlarged the shared lists on the prior frame.
		// The native-only provisional plan must not shrink them before Ribbon prepares again.
		if (sortCapacity != maxEntries && (!ribbonRuntime.available || sortCapacity < maxEntries)) {
			try {
				CreateSortResources();
			} catch (const std::exception& e) {
				logger::error("[GPU Particles] Sort buffer rebuild failed ({}); previous transaction retained", e.what());
			}
		}
	}

	// An invalidated generation compiles lazily once. A failed generation stays
	// disabled until explicit cache invalidation or resource setup, never recompiling per frame.
	if (!renderVS || !renderPS || !simulateCS || !emitCS)
		CreateShaders();

	// The sprite sampler is part of that list: without it the pixel shader samples an
	// unbound slot, which returns zero, so the frame would draw black sprites rather
	// than no sprites at all.
	if (!renderVS || !renderPS || !simulateCS || !emitCS || !additiveBlendState || !linearClampSampler)
		return;

	// Frustum culling is disabled again (2026-10-18). The engine / CS already removes off
	// screen particles before they reach this pass, and the hardware depth test hides
	// whatever is behind geometry, so drawing the full slot range costs nothing that can be
	// measured. When the per emitter cull was enabled, the profiler's
	// Upscaling::EncodeTexture time also appeared to accumulate, which is not explained yet;
	// until that is understood the pass stays off.
	//
	// The whole culled path is kept, commented, and can be restored as a block:
	// CreateShaders() (the culled VS variant and CullCS.hlsl), SetupResources() /
	// the buffer rebuild below (CreateCullingResources), the per emitter pass in the draw
	// loop, and the indirect draw call. See docs/design/culling-indirect.md section 20.16
	// for the observation and the restored-then-disabled history.

	auto& main = renderer->GetRuntimeData().renderTargets[RE::RENDER_TARGETS::kMAIN];
	if (!main.RTV || !main.texture)
		return;

	// Step 3 of docs/particle-emission-pool.md section 10: every loaded emitter owns
	// its own slot range, so the pool is sized by the sum of the quotas (see
	// ComputeTotalSlots). Clamping to bufferCapacity repeats what the buffers already
	// hold, and keeps a failed rebuild from dispatching outside the UAV.
	const uint32_t totalSlots = std::min(ComputeTotalSlots(), bufferCapacity);
	if (totalSlots == 0 && !QueryRibbonFrameState(globals::state->frameCount, ribbonPublished))
		return;

	// Publishes the slot count the settings UI shows, and consumes the readback request
	// DrawSettings left on the previous frame. Both are bookkeeping for that readout only:
	// the draw itself never depends on either.
	lastActiveParticles = totalSlots;
	// The diagnostic frame is decided HERE, before frameIndex advances (it is consumed by
	// post increment further down: perFrame.frameIndex = frameIndex++), and every consumer
	// below shares this one value. A test repeated after that line reads a different frame -
	// which is exactly the off by one this replaces: the window readback ran on the frames
	// stored as 0, 30, 60 while the log line ran on 29, 59, 89. The two therefore never met,
	// so the log always described a probe the readback had already invalidated, and the panel
	// showed n/a for every emitter on the frames its numbers were printed
	// (docs/particle-emission-pool.md section 17.9).
	const bool diagFrame = (updateTiming.frameIndex % 30) == 0;

	// The diagnostics are expensive - the readbacks stall the pipeline, the screen
	// measurement copies the whole render target twice, the clip probe costs the particle
	// pass its early-Z rejection, and the log lines format and flush every 30th frame -
	// so they run only while the GPUParticles panel is on screen and the request behind
	// them is live. The request flags are sticky checkboxes, so without the panel gate
	// all of this kept running with the GUI closed (docs/issues/performance.md).
	const bool diagnosticFrame = diagFrame && panelVisible;

	// The clip probe runs on the diagnostic frames and only when the panel asked for it.
	// A pixel shader that writes to a UAV makes D3D11 run the depth test before the
	// shader, so the whole particle pass loses its early-Z rejection, and every fragment
	// that overlaps the same address serialises on it. That cost belongs to a diagnostic,
	// not to the shipping draw, so the probe is a shader variant of its own and is bound
	// on these frames only (docs/issues/performance.md).
	const bool clipProbeActive = clipProbeRequested && diagnosticFrame && renderPSProbe;

	// With the probe switched off there is no GPU position to show, so the overlay's
	// second crosshair is withdrawn rather than left pointing at an old frame. While it
	// is switched on the last sample stays: the probe only runs on the diagnostic frames,
	// so clearing it every frame would make the crosshair flicker.
	if (!clipProbeRequested)
		lastProbeValid = false;
	// Captured and cleared rather than only cleared: the per emitter live counts at the
	// end of the emitter loop are the other consumer of this request, and they run after
	// the simulation step. Both readbacks stall the pipeline, so they run only while the
	// panel asked for them AND on the same 1-in-30 cadence the log lines use. They used
	// to run on every 30th frame whether or not anybody was looking, which put a
	// periodic hitch into ordinary play (docs/issues/performance.md).
	const bool readbackCounts = countReadbackRequested && diagnosticFrame;
	countReadbackRequested = false;

#if 0 // TEMP DISABLED: superseded by the live DIAG probe further down (docs/particle-emission-pool.md section 17); kept for reference only, and it would not compile as written - its worldOrigin did not survive the emitter loop restructure
	// TEMP DIAGNOSTIC (docs/PLAN.md section 30 A/B probe; drop once the source anchor is
	// settled). Throttled to every 30th frame and logged once before and once after the
	// SetCameraData call below, so one frame shows both sides of that call:
	//   world  ResolveWorldOrigin(): the absolute world source the sim interpolates
	//   eye    Util::GetEyePosition(): what RenderVS / CullCS subtract (PerFrameCB, b1)
	//   cached frameBufferCached.GetCameraPosAdjust(): the last per-frame upload the Map /
	//          Unmap hook saw, i.e. the register(b12) CameraPosAdjust snapshot
	//   cam    WorldRootCamera()->world.translate: the camera the engine renders with
	//   player player->GetPosition(): the FollowPlayer emission reference
	// Reading: if eye tracks cam (metres off the player) the subtract is right and the
	// residual lives in the b12 matrices; if eye tracks player, or sits between player and
	// cam, the subtract itself is the bug.
	// A second line (DIAGM) dumps the register(b12) CameraView / CameraProj matrices next to
	// the main camera's own worldToCam rotation, for the same before / after pair, so one
	// frame also shows whether SetCameraData moves those matrices (docs/PLAN.md section 30.3).
	// diagFrame itself is resolved once near the top of Draw(), before frameIndex advances,
	// and is shared by every consumer (docs/particle-emission-pool.md section 17.9).
	auto diagLog = [&](const char* a_tag) {
		if (!diagFrame)
			return;
		const RE::NiPoint3 eye = Util::GetEyePosition();
		const auto& cached = globals::game::frameBufferCached.GetCameraPosAdjust();
		RE::NiCamera* cam = RE::Main::WorldRootCamera();
		const RE::NiPoint3 camPos = cam ? cam->world.translate : RE::NiPoint3{};
		const RE::NiPoint3 playerPos = globals::game::player ? globals::game::player->GetPosition() : RE::NiPoint3{};
		const float3 renderOrigin = worldOrigin - float3(eye.x, eye.y, eye.z);
		logger::info(
			"[GPU Particles] DIAG[{}] follow={} world=({}, {}, {}) eye=({}, {}, {}) cached=({}, {}, {}) cam=({}, {}, {}) player=({}, {}, {}) render=({}, {}, {}) dEyeCam={} dEyePlayer={} dCamPlayer={}",
			a_tag, settings.FollowPlayer,
			worldOrigin.x, worldOrigin.y, worldOrigin.z,
			eye.x, eye.y, eye.z,
			cached.x, cached.y, cached.z,
			camPos.x, camPos.y, camPos.z,
			playerPos.x, playerPos.y, playerPos.z,
			renderOrigin.x, renderOrigin.y, renderOrigin.z,
			eye.GetDistance(camPos), eye.GetDistance(playerPos), camPos.GetDistance(playerPos));

		// Matrix probe, take two (docs/PLAN.md section 30.4). The first version compared
		// worldToCam's 3x3 against the cached CameraView 3x3 and read the inevitable
		// mismatch as "b12 is stale". worldToCam carries the projection scale, so its row
		// lengths are the projection diagonal; comparing it row for row against a
		// pure-rotation matrix compares different units. Both blocks are printed
		// row-normalised here, so camW2Crot and cacheB12rot are directly comparable.
		if (cam) {
			const float* w2c = &cam->GetRuntimeData().worldToCam[0][0];
			const float* cacheView = reinterpret_cast<const float*>(&globals::game::frameBufferCached.GetCameraView());
			float camRot[3][3];
			float cacheRot[3][3];
			NormalizeRows3x3(w2c, camRot);
			NormalizeRows3x3(cacheView, cacheRot);
			logger::info(
				"[GPU Particles] DIAGM[{}] camW2Crot=[{:.5f},{:.5f},{:.5f}][{:.5f},{:.5f},{:.5f}][{:.5f},{:.5f},{:.5f}] cacheB12rot=[{:.5f},{:.5f},{:.5f}][{:.5f},{:.5f},{:.5f}][{:.5f},{:.5f},{:.5f}]",
				a_tag,
				camRot[0][0], camRot[0][1], camRot[0][2], camRot[1][0], camRot[1][1], camRot[1][2], camRot[2][0], camRot[2][1], camRot[2][2],
				cacheRot[0][0], cacheRot[0][1], cacheRot[0][2], cacheRot[1][0], cacheRot[1][1], cacheRot[1][2], cacheRot[2][0], cacheRot[2][1], cacheRot[2][2]);
		}

		// Matrix probe, take three: read the register(b12) buffer the vertex shader is
		// actually bound to, instead of the CPU snapshot above. The snapshot only shows
		// what the Map / Unmap hook last saw, so it cannot prove what the VS reads at
		// Draw() time. Fetch the slot-12 binding straight from the context, copy the
		// engine per-frame buffer into a staging mirror and print its rotation
		// row-normalised, so gpuB12rot lines up with camW2Crot (docs/PLAN.md section 30.4).
		// The same read now also prints the CameraProj diagonal, the last unverified
		// register(b12) block, against the main camera's own projection scale (section 31).
		{
			ID3D11Buffer* enginePerFrame = *globals::game::perFrame.get();
			ID3D11Buffer* vsSlot12 = nullptr;
			ID3D11Buffer* csSlot12 = nullptr;
			context->VSGetConstantBuffers(12, 1, &vsSlot12);
			context->CSGetConstantBuffers(12, 1, &csSlot12);

			globals::FrameBuffer gpuFrame{};
			bool gpuRead = false;
			if (enginePerFrame) {
				D3D11_BUFFER_DESC perFrameDesc{};
				enginePerFrame->GetDesc(&perFrameDesc);

				// The engine per-frame buffer is dynamic, so it rejects D3D11_MAP_READ
				// directly; copy it into a staging mirror that Map can open read-only.
				// CopyResource needs matching sizes, so the mirror copies ByteWidth.
				D3D11_BUFFER_DESC stagingDesc{};
				stagingDesc.Usage = D3D11_USAGE_STAGING;
				stagingDesc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
				stagingDesc.ByteWidth = perFrameDesc.ByteWidth;
				ID3D11Buffer* staging = nullptr;
				if (stagingDesc.ByteWidth > 0 &&
					SUCCEEDED(globals::d3d::device->CreateBuffer(&stagingDesc, nullptr, &staging)) && staging) {
					context->CopyResource(staging, enginePerFrame);
					D3D11_MAPPED_SUBRESOURCE mapped{};
					if (SUCCEEDED(context->Map(staging, 0, D3D11_MAP_READ, 0, &mapped))) {
						std::memcpy(&gpuFrame, mapped.pData, std::min<size_t>(perFrameDesc.ByteWidth, sizeof(globals::FrameBuffer)));
						context->Unmap(staging, 0);
						gpuRead = true;
					}
					staging->Release();
				}
			}

			float gpuRot[3][3] = {};
			const float* gpuViewFlat = reinterpret_cast<const float*>(&gpuFrame.CameraView);
			if (gpuRead)
				NormalizeRows3x3(reinterpret_cast<const float*>(&gpuFrame.CameraView), gpuRot);

			// Projection probe (docs/PLAN.md section 31): the remaining unverified
			// register(b12) block. Print the diagonal of the GPU side CameraProj next to
			// the CPU snapshot's and the main camera's own projection scale. The main
			// camera's projection scale is worldToCam's row lengths (section 30.3: its 3x3
			// is the pure rotation CameraView, so the row lengths are the projection
			// diagonal). A perspective projection has [0][0] == f / aspect and [1][1] == f,
			// so if gpuProjDiag tracks camProjScale the b12 CameraProj is the main camera's
			// and the stale projection theory is dead; if it tracks a shadow / other camera
			// instead, the projection really is stale and the draw needs its own copy.
			float gpuProjDiag[4] = {};
			float cacheProjDiag[4] = {};
			float camProjScale[3] = {};
			if (gpuRead) {
				const float* gpuProjFlat = reinterpret_cast<const float*>(&gpuFrame.CameraProj);
				for (int i = 0; i < 4; ++i)
					gpuProjDiag[i] = gpuProjFlat[i * 5];
			}
			{
				const float* cacheProjFlat = reinterpret_cast<const float*>(&globals::game::frameBufferCached.GetCameraProj());
				for (int i = 0; i < 4; ++i)
					cacheProjDiag[i] = cacheProjFlat[i * 5];
			}
			if (cam) {
				const float* w2c = &cam->GetRuntimeData().worldToCam[0][0];
				for (int row = 0; row < 3; ++row) {
					const float x = w2c[row * 4 + 0];
					const float y = w2c[row * 4 + 1];
					const float z = w2c[row * 4 + 2];
					camProjScale[row] = std::sqrt(x * x + y * y + z * z);
				}
			}

			logger::info(
				"[GPU Particles] DIAGB[{}] perFramePtr={} vsSlot12={} csSlot12={} vsIsEngine={} csIsEngine={} gpuRead={} gpuPosAdjust=({:.4f},{:.4f},{:.4f}) viewT=({:.4f},{:.4f},{:.4f},{:.4f}) gpuB12rot=[{:.5f},{:.5f},{:.5f}][{:.5f},{:.5f},{:.5f}][{:.5f},{:.5f},{:.5f}] gpuProjDiag=({:.6f},{:.6f},{:.6f},{:.6f}) cacheProjDiag=({:.6f},{:.6f},{:.6f},{:.6f}) camProjScale=({:.6f},{:.6f},{:.6f})",
				a_tag,
				static_cast<const void*>(enginePerFrame), static_cast<const void*>(vsSlot12), static_cast<const void*>(csSlot12),
				enginePerFrame && vsSlot12 == enginePerFrame, enginePerFrame && csSlot12 == enginePerFrame, gpuRead,
				gpuFrame.CameraPosAdjust.x, gpuFrame.CameraPosAdjust.y, gpuFrame.CameraPosAdjust.z,
				gpuViewFlat[12], gpuViewFlat[13], gpuViewFlat[14], gpuViewFlat[15],
				gpuRot[0][0], gpuRot[0][1], gpuRot[0][2], gpuRot[1][0], gpuRot[1][1], gpuRot[1][2], gpuRot[2][0], gpuRot[2][1], gpuRot[2][2],
				gpuProjDiag[0], gpuProjDiag[1], gpuProjDiag[2], gpuProjDiag[3],
				cacheProjDiag[0], cacheProjDiag[1], cacheProjDiag[2], cacheProjDiag[3],
				camProjScale[0], camProjScale[1], camProjScale[2]);
		}
	};
	diagLog("before");
#endif // TEMP DISABLED: DIAG / DIAGM / DIAGB

	// The draw runs after the water / cubemap / shadow passes have re-uploaded the
	// engine per frame buffer with their own cameras. Those leave the register(b12)
	// CameraView / CameraProj pointing at the wrong camera, so a particle absolute
	// world position is projected with a stale orientation and drags along with the
	// camera in third person and TFC.
	//
	// Re-establish the active camera the same way TerrainBlending.cpp does before its
	// pass, so the b12 matrices and the shadow state posAdjust (Util::GetEyePosition())
	// both describe the main camera again (docs/PLAN.md section 30).
	// Re-establish the active camera the same way TerrainBlending.cpp does before its
	// pass, so the b12 matrices and the shadow state posAdjust (Util::GetEyePosition())
	// both describe the main camera again (docs/PLAN.md section 30).
	//
	// The camera can be gone: the post processing entry point also runs for the
	// menus, and a frame without a world camera has no camera to restore.
	if (RE::NiCamera* worldCamera = RE::Main::WorldRootCamera())
		globals::game::graphicsState->SetCameraData(worldCamera, 1);
	// diagLog("after"); // TEMP DISABLED: debug instrumentation (docs/PLAN.md section 30)

	PerFrameData perFrame = updateTiming;
	// The spare dword carries the soft particle UV probe to RenderPS.hlsl (see
	// kPerFrameFlagSoftUVPositionCS). Neither compute pass nor the vertex shader reads it, and
	// the pixel shader needs to know which of the two depth sampling paths this frame uses.
	perFrame.padding0 = settings.SoftParticleUVPath == static_cast<int>(SoftParticleUV::PositionCS) ?
	                        kPerFrameFlagSoftUVPositionCS :
	                        0u;
	// The projection probe shares that dword: bits 1-4 hold a DebugProjectionMode and
	// RenderVS.hlsl switches on them (docs/particle-emission-pool.md section 17). Clamped
	// rather than trusted, because the settings file is hand editable and an out of range
	// value would otherwise select a mode the shader has no branch for.
	const int projectionMode = std::clamp(settings.ProjectionProbe, 0, static_cast<int>(DebugProjectionMode::TransposeLateral));
	perFrame.padding0 |= static_cast<uint32_t>(projectionMode) << kPerFrameFlagProjectionShift;
	// The camera position this draw subtracts is picked by the Camera Origin probe; the value the
	// engine's own buffer carries is resolved alongside it so the diagnostic can print both. The
	// matrices themselves are not chosen here at all - they come from the engine's per frame buffer
	// read live, verbatim (docs/issues/camera-space-saga.md section 39.11).
	float3 uploadedCameraPos{};
	float3 engineCameraPos{};
	MatrixSource matrixSource = MatrixSource::CachedPair;
	const bool volumeCameraMirrorValid = HasUsableProjection(
		reinterpret_cast<const float*>(&globals::game::frameBufferCached.data.CameraView),
		reinterpret_cast<const float*>(&globals::game::frameBufferCached.data.CameraProj));
	const bool cameraResolvedThisFrame = ResolveCameraMatrices(perFrame, uploadedCameraPos, engineCameraPos, matrixSource);
	volumeVisibilityAttempt.mirror = volumeCameraMirrorValid;
	volumeVisibilityAttempt.resolved = cameraResolvedThisFrame;
	volumeVisibilityAttempt.previousCamera = !cameraResolvedThisFrame && lastPerFrameValid;
	if (!cameraResolvedThisFrame) {
		// No camera this frame. The last valid block is used instead of the zero matrices
		// the failed resolve left behind: a camera one frame old is still a camera,
		// while zero matrices project nothing and would be reported as valid. Without a
		// previous block there is nothing to draw with, so the frame is skipped.
		if (!lastPerFrameValid)
			return;
		perFrame.cameraView = lastPerFrame.cameraView;
		perFrame.cameraProj = lastPerFrame.cameraProj;
		perFrame.cameraViewProj = lastPerFrame.cameraViewProj;
		perFrame.cameraViewInverse = lastPerFrame.cameraViewInverse;
		perFrame.cameraPosAdjust = lastPerFrame.cameraPosAdjust;
		// The selector bit goes with the matrices: the cached block was uploaded with
		// the cached bit, so a restored matrix and a mismatched selector would project
		// with the wrong expression. The frame's other flags (soft UV, projection mode,
		// tint) are kept as they are.
		perFrame.padding0 = (perFrame.padding0 & ~kPerFrameFlagTerrainViewProj) | (lastPerFrame.padding0 & kPerFrameFlagTerrainViewProj);
		uploadedCameraPos = float3(lastPerFrame.cameraPosAdjust.x, lastPerFrame.cameraPosAdjust.y, lastPerFrame.cameraPosAdjust.z);
		engineCameraPos = lastEngineCameraPos;
	} else {
		lastEngineCameraPos = engineCameraPos;
	}
	const int cameraOriginProbe = std::clamp(settings.CameraOriginProbe, 0, static_cast<int>(CameraOriginSource::CameraObject));
	const char* cameraOriginName = "eye";
	if (cameraOriginProbe == static_cast<int>(CameraOriginSource::EngineFrameBuffer)) {
		cameraOriginName = "cached(b12)";
	} else if (cameraOriginProbe == static_cast<int>(CameraOriginSource::CameraObject)) {
		cameraOriginName = "camera";
	}
	// The panel reports this exact value instead of asking the camera again: DrawSettings() runs
	// after this frame's Draw(), and a second query is free to return something the vertex shader
	// never saw - which is the class of mistake the readout exists to catch.
	lastCameraPos = uploadedCameraPos;
	// Uploaded last, once every Emit / Simulate pass has already run: the probe position is read
	// by RenderVS.hlsl alone, so it never reaches the particle buffer, and the panel's ParticlePos
	// readout keeps reporting what the simulation itself produced.
	perFrame.debugParticlePos = float4(settings.InjectX, settings.InjectY, settings.InjectZ, 0.0f);
	// Bit 6: solid magenta output from RenderPS. Same spare dword as the probes above.
	if (settings.DebugTintMagenta) {
		perFrame.padding0 |= 1u << 6;
	}
	// Bit 24: the material's colour comes from the sprite's own RGB instead of the
	// emitter's colour key (Settings::UseTextureColor). The same spare dword as the
	// probes above, so the GPU layout does not change: no field is added and no buffer
	// grows. The shader decides the source once, before the material is composed.
	if (settings.UseTextureColor) {
		perFrame.padding0 |= kPerFrameFlagUseTextureColor;
	}
	if (settings.EnableScreenSpaceBounce && settings.DebugVisualizeBounce) {
		perFrame.padding0 |= kPerFrameFlagDebugIsolateBounce;
	}
	// The material diagnostics, in the bits above the probes (see kPerFrameFlagDiag*). They
	// are session only - they are not part of the settings file - and they change what the
	// pixel shader does with the sprite, nothing else: the blend state, the sort and the
	// draw itself are untouched.
	const MaterialDiagnostics& diagnostics = materialDiagnostics;
	// The material stage diagnostics (GPUParticles::MaterialStageDiagnostics) and the
	// legacy material diagnostics are MUTUALLY EXCLUSIVE: while a stage diagnostic is on,
	// the legacy switches are not packed at all, so a legacy switch left switched on
	// cannot quietly change the baseline the stage diagnostic measures. The shader
	// ignores them as well (see RenderPS.hlsl), so the guarantee does not rest on this
	// side alone.
	//
	// Every field is clamped rather than trusted: they are numbers, and a value the
	// shader has no branch for must not reach it.
	const uint32_t stageDiagnosticMode = static_cast<uint32_t>(std::clamp(
		diagnostics.stageDiagnosticMode, 0, static_cast<int>(MaterialStageDiagnosticMode::CumulativeError)));
	// The shadow diagnostics are a THIRD group, and they are mutually exclusive with
	// the two material groups: a shadow diagnostic replaces the material entirely, so
	// neither the legacy switches nor the stage diagnostic may change what it shows.
	// While one of them is on, neither of the others is packed at all - and the
	// shader ignores them as well (see RenderPS.hlsl), so the guarantee does not rest
	// on this side alone.
	//
	// The shadow diagnostic wins over the material diagnostics: it is the one that
	// answers the question the material diagnostics cannot (the shadow is gathered
	// from the scene, not out of the material).
	const uint32_t shadowDiagnosticMode = static_cast<uint32_t>(std::clamp(
		shadowDiagnostics.mode, 0, static_cast<int>(ShadowDiagnosticMode::Fade)));
	const uint32_t diagnosticView = static_cast<uint32_t>(std::clamp(diagnostics.view, 0, static_cast<int>(MaterialView::SampledAlpha)));
	const uint32_t diagnosticAlphaCount = static_cast<uint32_t>(std::clamp(diagnostics.alphaCount, 0, 2));
	if (shadowDiagnosticMode != static_cast<uint32_t>(ShadowDiagnosticMode::Off)) {
		perFrame.padding0 |= (shadowDiagnosticMode << kPerFrameFlagShadowDiagModeShift) & (kPerFrameFlagShadowDiagModeMask << kPerFrameFlagShadowDiagModeShift);
	} else if (stageDiagnosticMode != static_cast<uint32_t>(MaterialStageDiagnosticMode::Off)) {
		// The stage goes through the same rule as the panel: the sample has no
		// independent expectation, so the error modes start at the colour key. The flags
		// therefore cannot carry a combination the shader would have to refuse.
		const uint32_t stageDiagnosticStage = static_cast<uint32_t>(std::clamp(
			NormalizeStageDiagnosticStage(static_cast<int>(stageDiagnosticMode), diagnostics.stageDiagnosticStage),
			0, static_cast<int>(MaterialStage::Fog)));
		const uint32_t stageDiagnosticInput = static_cast<uint32_t>(std::clamp(
			diagnostics.stageDiagnosticInput, 0, static_cast<int>(MaterialStageInput::Fixed)));
		const uint32_t stageDiagnosticFixed = static_cast<uint32_t>(std::clamp(diagnostics.stageDiagnosticFixedRGB, 0, 3));
		perFrame.padding0 |= (stageDiagnosticMode << kPerFrameFlagStageDiagModeShift) & (kPerFrameFlagStageDiagModeMask << kPerFrameFlagStageDiagModeShift);
		perFrame.padding0 |= (stageDiagnosticStage << kPerFrameFlagStageDiagStageShift) & (kPerFrameFlagStageDiagStageMask << kPerFrameFlagStageDiagStageShift);
		perFrame.padding0 |= (stageDiagnosticInput << kPerFrameFlagStageDiagInputShift) & (kPerFrameFlagStageDiagInputMask << kPerFrameFlagStageDiagInputShift);
		perFrame.padding0 |= (stageDiagnosticFixed << kPerFrameFlagStageDiagFixedShift) & (kPerFrameFlagStageDiagFixedMask << kPerFrameFlagStageDiagFixedShift);
	} else {
		if (diagnostics.whiteRGB)
			perFrame.padding0 |= kPerFrameFlagDiagWhiteRGB;
		if (diagnostics.ignoreAlpha)
			perFrame.padding0 |= kPerFrameFlagDiagIgnoreAlpha;
		if (diagnostics.bypassColorKey)
			perFrame.padding0 |= kPerFrameFlagDiagBypassColorKey;
		if (diagnostics.bypassFade)
			perFrame.padding0 |= kPerFrameFlagDiagBypassFade;
		if (diagnostics.bypassFog)
			perFrame.padding0 |= kPerFrameFlagDiagBypassFog;
		if (diagnostics.straightOutput)
			perFrame.padding0 |= kPerFrameFlagDiagStraightOutput;
		perFrame.padding0 |= (diagnosticView << kPerFrameFlagDiagViewShift) & (kPerFrameFlagDiagViewMask << kPerFrameFlagDiagViewShift);
		perFrame.padding0 |= (diagnosticAlphaCount << kPerFrameFlagDiagAlphaShift) & (kPerFrameFlagDiagAlphaMask << kPerFrameFlagDiagAlphaShift);
	}
	// One alpha application is the shipping premultiplied path, not a diagnostic.
	constexpr auto hasLegacyOverride = [](const MaterialDiagnostics& material, uint32_t view, uint32_t alphaCount) {
		return view != 0u || alphaCount != 1u || material.whiteRGB || material.ignoreAlpha ||
			material.bypassColorKey || material.bypassFade || material.bypassFog || material.straightOutput;
	};
	constexpr MaterialDiagnostics defaultMaterial{};
	static_assert(!hasLegacyOverride(defaultMaterial, defaultMaterial.view, defaultMaterial.alphaCount));
	static_assert(hasLegacyOverride(defaultMaterial, 0, 0) && hasLegacyOverride(defaultMaterial, 0, 2));
	const bool shadingDiagnostic = shadowDiagnosticMode || stageDiagnosticMode ||
		hasLegacyOverride(diagnostics, diagnosticView, diagnosticAlphaCount);
	const auto& engineMotion = renderer->GetRuntimeData().renderTargets[RE::RENDER_TARGETS::kMOTION_VECTOR];
	ID3D11RenderTargetView* motionTarget = nullptr;
	auto* additiveDrawBlend = additiveBlendState.get();
	auto* transparentDrawBlend = premultipliedBlendState.get();
	const bool sameMainEye = (uploadedCameraPos - engineCameraPos).LengthSquared() <= 0.01f;
	if (settings.TransparentMotionVectors && !REL::Module::IsVR() && cameraResolvedThisFrame && volumeCameraMirrorValid &&
		sameMainEye && !clipProbeActive && projectionMode == 0 && cameraOriginProbe == 0 &&
		!settings.DebugTintMagenta && !shadingDiagnostic &&
		GPUParticlesSceneMotion::CompatibleTargets(globals::d3d::device, main.RTV, main.texture, engineMotion.RTV, engineMotion.texture)) {
		auto* add = sceneMotionBlends.Get(globals::d3d::device, additiveDrawBlend, 0);
		auto* alpha = sceneMotionBlends.Get(globals::d3d::device, transparentDrawBlend, 1);
		if (add && alpha) {
			motionTarget = engineMotion.RTV;
			additiveDrawBlend = add;
			transparentDrawBlend = alpha;
			perFrame.padding0 |= GPUParticlesSceneMotion::DrawFlag;
		}
	}
	perFrameCB->Update(perFrame);
	// What the panel's predictions run through: the exact block this draw uploaded. DrawSettings()
	// runs after Draw() for the same frame, so this is the same set of matrices the vertex shader
	// saw rather than a second query that could differ.
	lastPerFrame = perFrame;
	lastPerFrameValid = true;

	// TEMP DIAGNOSTIC (docs/particle-emission-pool.md section 17). One line every 30th frame,
	// and only on those frames is the engine's per frame buffer - the shader's register(b12) -
	// read back, because it costs a pipeline stall and it is the only way to see which matrices
	// this draw really projects with. The line carries three independent answers:
	//   1. b1MatchesB12: the origin this frame uploaded against the engine's CameraPosAdjust out
	//      of the same upload. A false means this draw projects with a camera position the rest
	//      of the frame does not agree with - the one state the origin probe creates on purpose,
	//      so read it together with originSrc;
	//   2. the emission source, the eye, the difference between them and the source's distance to
	//      the player and the camera, so "the source sits where it should" needs no arithmetic
	//      on the reader's side. playerRender is that same difference taken from the player's own
	//      reference position instead, i.e. where the sim would spawn if FollowPlayer alone had
	//      its say, and srcOverride says whether the panel's source override is what put the
	//      source there (section 17.9) - so "which of the three is driving this frame" is one
	//      line, not a deduction;
	//   3. perFrameUpload, the block this frame handed to perFrameCB->Update() (its size printed
	//      with it). It is the CPU side of register(b1) rather than a GPU readback - a dynamic
	//      constant buffer cannot be copied into staging - and what makes it worth printing next
	//      to the injection is that it is the value the probe modes above project with, so
	//      "the shader never saw my number" stops being a hypothesis;
	//   4. probeNdc: where the CPU predicts the read back particle lands, computed through the CPU
	//      twin of the vertex shader with the same matrices. The measured position comes from the
	//      DRAW probe (the grid of pixel differences); agreement clears the vertex stage, a
	//      disagreement is the vertex stage's own problem.
	// diagFrame is the one value resolved at the top of Draw(), before frameIndex advanced:
	// it must not be re-evaluated past that point or this log describes a different frame
	// than the readback above it (docs/particle-emission-pool.md section 17.9).
	// The pixel diff probe is the one diagnostic that can visibly hitch (it allocates a full
	// screen resolve + staging pair per measurement), so it runs only while the panel's
	// "measure on screen" box is ticked, on the same 1-in-30 frames the log line uses.
	const bool measureFrame = diagnosticFrame && screenMeasureRequested;
	if (diagnosticFrame) {
		const RE::NiPoint3 eye = Util::GetEyePosition();
		const auto& cached = globals::game::frameBufferCached.GetCameraPosAdjust();
		RE::NiCamera* cam = RE::Main::WorldRootCamera();
		const RE::NiPoint3 camPos = cam ? cam->world.translate : RE::NiPoint3{};
		const RE::NiPoint3 playerPos = globals::game::player ? globals::game::player->GetPosition() : RE::NiPoint3{};
		const int diagEmitterIndex = emitters.empty() ? -1 : std::clamp(attachTargetEmitter, 0, static_cast<int>(emitters.size()) - 1);
		const float3 worldOrigin = diagEmitterIndex < 0 ? float3(0.0f, 0.0f, 0.0f) : ResolveWorldOrigin(emitters[diagEmitterIndex]);
		const float3 eyeFloat = float3(perFrame.cameraPosAdjust.x, perFrame.cameraPosAdjust.y, perFrame.cameraPosAdjust.z);

		// The engine's own per frame data, taken from the CPU side mirror - the same
		// source the matrices come from. Reading it back from the GPU instead would
		// cost a stall every 30th frame for numbers the mirror already holds.
		const globals::FrameBuffer& engineFrame = globals::game::frameBufferCached.data;
		const auto& enginePos = engineFrame.CameraPosAdjust;
		const float3 b12Pos = float3(enginePos.x, enginePos.y, enginePos.z);
		const bool b1MatchesB12 = b12Pos.x == perFrame.cameraPosAdjust.x &&
		                          b12Pos.y == perFrame.cameraPosAdjust.y &&
		                          b12Pos.z == perFrame.cameraPosAdjust.z;

		const bool probeValid = diagEmitterIndex >= 0 && emitters[diagEmitterIndex].probeParticleValid;
		const float3 probeWorld = probeValid ? emitters[diagEmitterIndex].probeParticlePosition : float3(0.0f, 0.0f, 0.0f);
		// The prediction runs through the block this Draw actually uploaded, because that is what
		// RenderVS.hlsl projects with now: the matrices are ours rather than the engine's
		// register(b12) copy (docs/issues/camera-space-saga.md section 39.11). DIAGM prints the
		// block next to the engine's own, so a divergence is a number instead of an assumption.
		float2 probeNdc{};
		const bool haveProbeNdc = probeValid && ProjectToNdcUploaded(perFrame, probeWorld - eyeFloat, probeNdc);

		// What the SAME point projects to through a single pre-multiplied view-projection, i.e. the
		// matrix the terrain geometry draw uses. The projection probe can make the shader use
		// either the two matrices or this one, so printing both NDCs is what separates "the two
		// matrices are wrong" from "multiplying them in the shader is wrong": they agree for a
		// point at the camera and diverge in proportion to the view-space offset.
		float2 probeNdcTerrain{};
		const bool haveProbeNdcTerrain = probeValid && ProjectViewProjToNdc(perFrame.cameraViewProj, probeWorld - eyeFloat, probeNdcTerrain);

		// Both blocks below are printed row normalised: NiCamera::worldToCam carries the
		// projection scale on its rows (its row lengths are the projection diagonal, section
		// 30.3) while a view matrix does not, so comparing them unnormalised compares units.
		auto normalizeRows3x3 = [](const float* a_matrix, float a_out[3][3]) {
			for (int row = 0; row < 3; ++row) {
				const float* m = a_matrix + row * 4;
				const float length = std::sqrt(m[0] * m[0] + m[1] * m[1] + m[2] * m[2]);
				const float scale = length > 1e-6f ? 1.0f / length : 0.0f;
				for (int column = 0; column < 3; ++column)
					a_out[row][column] = m[column] * scale;
			}
		};
		const char* matrixSourceName = matrixSource == MatrixSource::TerrainViewProj ? "terrainViewProj" : "cachedPair";

		logger::info(
			"[GPU Particles] DIAG frame={} follow={} srcOverride={} mode={} originSrc={} matrixSrc={} origin=({:.2f},{:.2f},{:.2f}) world=({:.2f},{:.2f},{:.2f}) eye=({:.2f},{:.2f},{:.2f}) "
			"b12Pos=({:.2f},{:.2f},{:.2f}) b1MatchesB12={} enginePos=({:.2f},{:.2f},{:.2f}) cached=({:.2f},{:.2f},{:.2f}) cam=({:.2f},{:.2f},{:.2f}) "
			"player=({:.2f},{:.2f},{:.2f}) render=({:.2f},{:.2f},{:.2f}) playerRender=({:.2f},{:.2f},{:.2f}) dEyeCam={:.2f} dEyePlayer={:.2f} "
			"probe=({:.2f},{:.2f},{:.2f}) probeValid={} probeNdc=({:.4f},{:.4f}) probeNdcTerrain=({:.4f},{:.4f}) haveProbeNdc={} "
			"perFrameBytes={}",
			perFrame.frameIndex, settings.FollowPlayer, sourceOverride, projectionMode,
			cameraOriginName, matrixSourceName,
			uploadedCameraPos.x, uploadedCameraPos.y, uploadedCameraPos.z,
			worldOrigin.x, worldOrigin.y, worldOrigin.z,
			eye.x, eye.y, eye.z,
			b12Pos.x, b12Pos.y, b12Pos.z, b1MatchesB12,
			engineCameraPos.x, engineCameraPos.y, engineCameraPos.z,
			cached.x, cached.y, cached.z,
			camPos.x, camPos.y, camPos.z,
			playerPos.x, playerPos.y, playerPos.z,
			worldOrigin.x - uploadedCameraPos.x, worldOrigin.y - uploadedCameraPos.y, worldOrigin.z - uploadedCameraPos.z,
			playerPos.x - uploadedCameraPos.x, playerPos.y - uploadedCameraPos.y, playerPos.z - uploadedCameraPos.z,
			(uploadedCameraPos - float3(camPos.x, camPos.y, camPos.z)).Length(),
			(uploadedCameraPos - float3(playerPos.x, playerPos.y, playerPos.z)).Length(),
			probeWorld.x, probeWorld.y, probeWorld.z, probeValid,
			probeNdc.x, probeNdc.y, probeNdcTerrain.x, probeNdcTerrain.y, haveProbeNdc && haveProbeNdcTerrain,
			static_cast<int>(sizeof(perFrame)));

		// The matrices this frame actually uploaded, next to the engine's own copy of them.
		// This is the line the "which matrix does the terrain agree with" test reads. The last
		// four fields compare the two expressions the projection probe switches between: the
		// engine's pre-multiplied view-projection against the product of the two matrices this
		// block carries. A zero pairDiff means both expressions are the same transform, so a cloud
		// that lands differently between the two probe settings cannot be blamed on the matrices.
		float b1Rot[3][3] = {};
		normalizeRows3x3(reinterpret_cast<const float*>(&perFrame.cameraView), b1Rot);
		float b12Rot[3][3] = {};
		normalizeRows3x3(reinterpret_cast<const float*>(&engineFrame.CameraView), b12Rot);

		// Row major multiply in HLSL's order, spelled out so no transposed reading can hide a
		// difference: element [row][col] is row `row` of the left matrix dotted with column `col`
		// of the right one.
		const float* pairLeft = reinterpret_cast<const float*>(&perFrame.cameraProj);
		const float* pairRight = reinterpret_cast<const float*>(&perFrame.cameraView);
		float pairProduct[16] = {};
		for (int row = 0; row < 4; ++row) {
			for (int column = 0; column < 4; ++column) {
				float sum = 0.0f;
				for (int k = 0; k < 4; ++k)
					sum += pairLeft[row * 4 + k] * pairRight[k * 4 + column];
				pairProduct[row * 4 + column] = sum;
			}
		}
		const float* engineViewProj = reinterpret_cast<const float*>(&perFrame.cameraViewProj);
		float pairDiff = 0.0f;
		for (int i = 0; i < 16; ++i)
			pairDiff = std::max(pairDiff, std::abs(pairProduct[i] - engineViewProj[i]));

		logger::info(
			"[GPU Particles] DIAGM matrixSrc={} b1ViewRot=[{:.5f},{:.5f},{:.5f}][{:.5f},{:.5f},{:.5f}][{:.5f},{:.5f},{:.5f}] "
			"b12ViewRot=[{:.5f},{:.5f},{:.5f}][{:.5f},{:.5f},{:.5f}][{:.5f},{:.5f},{:.5f}] "
			"b1ProjDiag=({:.6f},{:.6f},{:.6f},{:.6f}) b12ProjDiag=({:.6f},{:.6f},{:.6f},{:.6f}) "
			"b1ViewProjDiag=({:.6f},{:.6f},{:.6f},{:.6f}) b12ViewProjDiag=({:.6f},{:.6f},{:.6f},{:.6f}) pairDiff={:.6f}",
			matrixSourceName,
			b1Rot[0][0], b1Rot[0][1], b1Rot[0][2], b1Rot[1][0], b1Rot[1][1], b1Rot[1][2], b1Rot[2][0], b1Rot[2][1], b1Rot[2][2],
			b12Rot[0][0], b12Rot[0][1], b12Rot[0][2], b12Rot[1][0], b12Rot[1][1], b12Rot[1][2], b12Rot[2][0], b12Rot[2][1], b12Rot[2][2],
			perFrame.cameraProj._11, perFrame.cameraProj._22, perFrame.cameraProj._33, perFrame.cameraProj._44,
			engineFrame.CameraProj._11, engineFrame.CameraProj._22, engineFrame.CameraProj._33, engineFrame.CameraProj._44,
			perFrame.cameraViewProj._11, perFrame.cameraViewProj._22, perFrame.cameraViewProj._33, perFrame.cameraViewProj._34,
			engineFrame.CameraViewProj._11, engineFrame.CameraViewProj._22, engineFrame.CameraViewProj._33, engineFrame.CameraViewProj._34,
			pairDiff);

		// The raw view matrix, unnormalised, because that is where the pitch lives. A view rotation
		// that is pitched down 88 degrees does NOT have unit rows in the engine's layout, and the
		// earlier belief that it does came from a camera that happened to be level. If the three row
		// lengths printed here are 1.0 while the camera is looking straight down, the matrix being
		// read is not the camera the rest of the frame renders with.
		const float* viewFlat = reinterpret_cast<const float*>(&perFrame.cameraView);
		const float rowLen0 = std::sqrt(perFrame.cameraView._11 * perFrame.cameraView._11 + perFrame.cameraView._12 * perFrame.cameraView._12 + perFrame.cameraView._13 * perFrame.cameraView._13);
		const float rowLen1 = std::sqrt(perFrame.cameraView._21 * perFrame.cameraView._21 + perFrame.cameraView._22 * perFrame.cameraView._22 + perFrame.cameraView._23 * perFrame.cameraView._23);
		const float rowLen2 = std::sqrt(perFrame.cameraView._31 * perFrame.cameraView._31 + perFrame.cameraView._32 * perFrame.cameraView._32 + perFrame.cameraView._33 * perFrame.cameraView._33);
		logger::info("[GPU Particles] DIAGV2 viewRaw=[{:.6f},{:.6f},{:.6f},{:.6f}][{:.6f},{:.6f},{:.6f},{:.6f}][{:.6f},{:.6f},{:.6f},{:.6f}][{:.6f},{:.6f},{:.6f},{:.6f}] rowLen=({:.6f},{:.6f},{:.6f}) viewT=({:.6f},{:.6f},{:.6f},{:.6f})",
			viewFlat[0], viewFlat[1], viewFlat[2], viewFlat[3],
			viewFlat[4], viewFlat[5], viewFlat[6], viewFlat[7],
			viewFlat[8], viewFlat[9], viewFlat[10], viewFlat[11],
			viewFlat[12], viewFlat[13], viewFlat[14], viewFlat[15],
			rowLen0, rowLen1, rowLen2, viewFlat[12], viewFlat[13], viewFlat[14], viewFlat[15]);

		// The rotund test for a rotation bug: is the rotation we are projecting with the rotation of
		// the camera the engine is rendering with RIGHT NOW? The engine's per frame buffer is written
		// by whichever pass uploaded it last, so its CameraView can belong to a shadow, water or
		// cubemap camera - exactly the kind of stale value that produces a fixed angular offset while
		// every individual number looks plausible. The live camera object is not a buffer snapshot,
		// so comparing the two here turns "is the matrix stale" into a number.
		//
		// NiCamera::worldToCam carries the projection scale on its rows, so both sides are row
		// normalised before the comparison; that is what makes the difference an angle rather than a
		// unit mismatch (docs/issues/camera-space-saga.md section 30.3).
		if (RE::NiCamera* liveCamera = RE::Main::WorldRootCamera()) {
			float liveRot[3][3] = {};
			normalizeRows3x3(&liveCamera->GetRuntimeData().worldToCam[0][0], liveRot);
			// Angle between the two rotations, from the trace of their relative rotation. Done on the
			// normalised 3x3 blocks so roll, pitch and yaw all count once.
			float relative = 0.0f;
			for (int i = 0; i < 3; ++i)
				for (int j = 0; j < 3; ++j)
					relative += liveRot[i][j] * b1Rot[i][j];
			const float cosine = std::clamp((relative - 1.0f) * 0.5f, -1.0f, 1.0f);
			logger::info("[GPU Particles] DIAGV3 liveCamViewRot=[{:.5f},{:.5f},{:.5f}][{:.5f},{:.5f},{:.5f}][{:.5f},{:.5f},{:.5f}] "
						 "angleToUploaded={:.3f} deg liveCamPos=({:.2f},{:.2f},{:.2f}) uploadedPos=({:.2f},{:.2f},{:.2f})",
				liveRot[0][0], liveRot[0][1], liveRot[0][2], liveRot[1][0], liveRot[1][1], liveRot[1][2], liveRot[2][0], liveRot[2][1], liveRot[2][2],
				(float)std::acos(cosine) * 57.29577951f,
				liveCamera->world.translate.x, liveCamera->world.translate.y, liveCamera->world.translate.z,
				uploadedCameraPos.x, uploadedCameraPos.y, uploadedCameraPos.z);
		}

		// The particle side of the same comparison, one line per emitter the readback found a
		// live slot for. Absent rather than zero when it did not: a zero position would read as
		// a measurement.
		for (size_t emitterIndex = 0; emitterIndex < emitters.size(); ++emitterIndex) {
			const auto& definition = emitters[emitterIndex];
			if (!definition.probeParticleValid)
				continue;
			logger::info("[GPU Particles] DIAGP emitter={} name='{}' particle=({:.2f},{:.2f},{:.2f}) dEye={:.2f} aliveInWindow={}/{}",
				emitterIndex, definition.name,
				definition.probeParticlePosition.x, definition.probeParticlePosition.y, definition.probeParticlePosition.z,
				(definition.probeParticlePosition - eyeFloat).Length(),
				definition.probeAliveInWindow, std::min(definition.quota, kProbeSlots));
		}
	}

	// The emission and simulation passes write the particle buffer and the draw reads it
	// straight back, so all three live inside a single state save.
	GPUParticlesTransmittance::ConsumerBindings transmittanceBindings(context, transmittanceConsumer,
		[](void* owner) { static_cast<GPUParticles*>(owner)->BindTransmittanceForScene(); }, this);
	BindTransmittanceForScene();
	Effects11Util::D3D11ScopedPostFxBackup stateBackup;
	stateBackup.Save(context);

	// The slots the shared backup does not reach: the vertex stage's own constant
	// buffers and views, the pixel stage's b12 and t17, the compute stage's later
	// views and UAVs, and the output merger's UAV slots. They used to be cleared
	// by hand at the end of this function and never given back, which cost the
	// engine its own bindings (docs/issues/deferred-state-backup.md).
	//
	// The guard owns the whole exit sequence, the shared backup included, so the
	// engine's bindings are put back whether the pass ends normally or not.
	GPUParticlesUtil::ScopedParticleStateBackup particleSlots(context, stateBackup);
	std::optional<GPUParticlesSceneMotion::ReadAliasScope> motionReadAliases;
	if (motionTarget) motionReadAliases.emplace(context, engineMotion.texture);
	GPUParticlesCross::DrawBindings crossSlots(context);
	std::optional<GPUParticlesRibbon::RenderBindings> ribbonSlots;
	ribbonSlots.emplace(context);
	PrepareRibbonConsumerResources();
	std::optional<GPUParticlesRibbon::ProducerBindings> ribbonDrawAliases;
	if(ribbonConsumer.available)ribbonDrawAliases.emplace(context,std::array<ID3D11Resource*,9>{RibbonProduction::Resource(ribbonRuntime.endpoints),RibbonProduction::Resource(ribbonRuntime.segments),RibbonProduction::Resource(ribbonRuntime.emitters),RibbonProduction::Resource(ribbonConsumer.points),sortSlotBuffer?sortSlotBuffer->resource.get():nullptr,sortKeyBuffer?sortKeyBuffer->resource.get():nullptr,sortSortedSlotBuffer?sortSortedSlotBuffer->resource.get():nullptr,sortBinBuffer?sortBinBuffer->resource.get():nullptr,sortRankBuffer?sortRankBuffer->resource.get():nullptr});

	auto* profiler = globals::profiler;

	// Point lighting now evaluates after UploadEmitterRenderData(lightingFrame) so
	// EmitterRenderData carries this frame's latest static and dynamic receiver policies.
	ParticleLighting::Frame lightingFrame(globals::state->frameCount);

	// Per emitter live counts, i.e. the number the pool actually let each emitter keep.
	// deadCountBuffer[i] is emitter i's freelist head, so alive_i = quota_i - head_i
	// exactly - no approximation and no second buffer to keep in step. Read back only
	// while the settings panel is open, because Map stalls the pipeline for the rest of
	// the frame; that stall is invisible in a menu, and the readback is 4 bytes per
	// emitter compared to walking the particle buffer, which is why the earlier "no
	// staging readback" decision (section 11.2) is revisited here. Without this number the
	// panel cannot show that an emitter is alive-but-empty, which is exactly the state a
	// starved emitter is in (section 14.5).
	if (readbackCounts && deadCountStaging && deadCountBuffer) {
		context->CopyResource(deadCountStaging->resource.get(), deadCountBuffer->resource.get());

		D3D11_MAPPED_SUBRESOURCE mapped{};
		if (SUCCEEDED(context->Map(deadCountStaging->resource.get(), 0, D3D11_MAP_READ, 0, &mapped))) {
			const uint32_t* heads = static_cast<const uint32_t*>(mapped.pData);
			for (size_t emitterIndex = 0; emitterIndex < emitters.size(); emitterIndex++) {
				const auto& definition = emitters[emitterIndex];
				// Clamped rather than trusted: the head is written by two compute passes, and
				// a count above the quota would underflow into a nonsense live count.
				const uint32_t free = std::min(heads[emitterIndex], definition.quota);
				emitters[emitterIndex].lastAliveCount = definition.quota - free;
			}

			context->Unmap(deadCountStaging->resource.get(), 0);
		}
	}

	// ParticlePos readout (docs/particle-emission-pool.md section 17): the position the
	// simulation just left in one representative live particle per emitter, so the panel can put
	// it next to where the cloud is drawn. The window is kProbeSlots wide and sits at the top of
	// the emitter's range - the slots EmitCS.hlsl is handing out right now - and the copy is a
	// byte range, which is why its offsets are multiples of the slot stride.
	if (readbackCounts && particleProbeStaging && particleBuffer) {
		for (auto& definition : emitters) {
			definition.probeParticleValid = false;
			definition.probeAliveInWindow = 0;
			if (definition.quota == 0)
				continue;

			const uint32_t window = std::min(definition.quota, kProbeSlots);
			const uint32_t firstSlot = definition.slotBase + definition.quota - window;
			const D3D11_BOX box{
				static_cast<UINT>(firstSlot * sizeof(ParticleData)), 0, 0,
				static_cast<UINT>((firstSlot + window) * sizeof(ParticleData)), 1, 1
			};
			context->CopySubresourceRegion(particleProbeStaging->resource.get(), 0, 0, 0, 0, particleBuffer->resource.get(), 0, &box);

			D3D11_MAPPED_SUBRESOURCE probeMapped{};
			if (FAILED(context->Map(particleProbeStaging->resource.get(), 0, D3D11_MAP_READ, 0, &probeMapped)))
				continue;

			const auto* slots = static_cast<const ParticleData*>(probeMapped.pData);
			for (uint32_t index = 0; index < window; ++index) {
				// The same two tests SimulateCS.hlsl and CullCS.hlsl use to call a slot dead:
				// maxLife == 0 means never simulated, life >= maxLife means already retired.
				const ParticleData& particle = slots[index];
				if (particle.maxLife <= 0.0f || particle.life >= particle.maxLife)
					continue;
				if (!definition.probeParticleValid) {
					definition.probeParticlePosition = particle.position;
					definition.probeParticleValid = true;
				}
				++definition.probeAliveInWindow;
			}

			DiagnoseCrossState(definition, slots, firstSlot, window);
			context->Unmap(particleProbeStaging->resource.get(), 0);
		}
	}
	// On the frames that carry no measurement the last measurement stays: the panel
	// keeps showing the last live slot instead of flipping to n/a between the
	// measurement frames. A reading that is no longer true is dropped where the thing
	// it describes is rebuilt - the pool and the emitters (InvalidateParticleProbes).

#if 0 // TEMP DISABLED: debug instrumentation (docs/PLAN.md section 32.2, probe C, DIAGP)
	// TEMP DIAGNOSTIC (docs/PLAN.md section 32.2, probe C): read the particle buffer back
	// after every emitter has emitted and simulated, so the positions below are exactly
	// what RenderVS.hlsl consumes this frame. The old section 31.2 block read one flat slot
	// range and referenced activeSlots (gone); this version walks each emitter's own range.
	// Three regions holding the same coordinates confirm the CPU published one point for
	// all three (INI data problem); three genuinely apart regions that still render as one
	// blob indict the DrawInstanced(StartInstanceLocation) / SV_InstanceID contract.
	// This whole block is disabled, so the test below is its own copy rather than the shared
	// diagFrame resolved at the top of Draw() - which is exactly the off by one section 17.9
	// fixed everywhere the code is live. Kept for reference only; do not revive as is.
	const bool diagFrameProbeC = (frameIndex % 30) == 0;
	if (diagFrameProbeC && particleBuffer) {
		D3D11_BUFFER_DESC pDesc{};
		particleBuffer->resource.get()->GetDesc(&pDesc);
		if (pDesc.ByteWidth > 0) {
			D3D11_BUFFER_DESC stagingDesc{};
			stagingDesc.Usage = D3D11_USAGE_STAGING;
			stagingDesc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
			stagingDesc.ByteWidth = pDesc.ByteWidth;
			ID3D11Buffer* staging = nullptr;
			if (SUCCEEDED(globals::d3d::device->CreateBuffer(&stagingDesc, nullptr, &staging)) && staging) {
				context->CopyResource(staging, particleBuffer->resource.get());
				D3D11_MAPPED_SUBRESOURCE mapped{};
				if (SUCCEEDED(context->Map(staging, 0, D3D11_MAP_READ, 0, &mapped))) {
					const ParticleData* slots = static_cast<const ParticleData*>(mapped.pData);
					const RE::NiPoint3 eye = Util::GetEyePosition();
					for (size_t ei = 0; ei < emitters.size(); ++ei) {
						const auto& def = emitters[ei];
						uint32_t alive = 0;
						uint32_t shown = 0;
						for (uint32_t local = 0; local < def.quota; ++local) {
							const ParticleData& p = slots[def.slotBase + local];
							if (p.maxLife <= 0.0f)
								continue;
							++alive;
							if (shown < 2) {
								const RE::NiPoint3 pos(p.position.x, p.position.y, p.position.z);
								logger::info(
									"[GPU Particles] DIAGP emitter={} name='{}' slot={} pos=({:.2f},{:.2f},{:.2f}) dEye={:.2f} vel=({:.2f},{:.2f},{:.2f}) life={:.3f}",
									ei, def.name, def.slotBase + local,
									pos.x, pos.y, pos.z, pos.GetDistance(eye),
									p.velocity.x, p.velocity.y, p.velocity.z, p.life);
								++shown;
							}
						}
						logger::info("[GPU Particles] DIAGP emitter={} name='{}' slotBase={} quota={} aliveSlots={}",
							ei, def.name, def.slotBase, def.quota, alive);
					}
					context->Unmap(staging, 0);
				}
				staging->Release();
			}
		}

		// Freelist heads: deadCountBuffer[ei] is emitter ei's stack top, so quota - head
		// is how many slots that emitter handed out this frame. It cross checks the alive
		// counts above (alive + free should equal quota).
		if (deadCountBuffer) {
			D3D11_BUFFER_DESC dcDesc{};
			deadCountBuffer->resource.get()->GetDesc(&dcDesc);
			D3D11_BUFFER_DESC dcStagingDesc{};
			dcStagingDesc.Usage = D3D11_USAGE_STAGING;
			dcStagingDesc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
			dcStagingDesc.ByteWidth = dcDesc.ByteWidth;
			ID3D11Buffer* dcStaging = nullptr;
			if (dcStagingDesc.ByteWidth > 0 &&
				SUCCEEDED(globals::d3d::device->CreateBuffer(&dcStagingDesc, nullptr, &dcStaging)) && dcStaging) {
				context->CopyResource(dcStaging, deadCountBuffer->resource.get());
				D3D11_MAPPED_SUBRESOURCE dcMapped{};
				if (SUCCEEDED(context->Map(dcStaging, 0, D3D11_MAP_READ, 0, &dcMapped))) {
					const uint32_t* heads = static_cast<const uint32_t*>(dcMapped.pData);
					for (size_t ei = 0; ei < emitters.size(); ++ei) {
						logger::info("[GPU Particles] DIAGP emitter={} name='{}' deadHead={} quota={}",
							ei, emitters[ei].name, heads[ei], emitters[ei].quota);
					}
					context->Unmap(dcStaging, 0);
				}
				dcStaging->Release();
			}
		}
	}
#endif // TEMP DISABLED: probe C, DIAGP

	// Pass 1.5 (cull) runs inside the per emitter draw loop below, not here: the pool is
	// hard partitioned per emitter, and CullCS.hlsl dispatches over one emitter's quota at
	// a time, so each emitter needs its own counter clear, its own dispatch and its own
	// indirect instance count immediately before its draw. A single pass over the whole
	// pool could not do that without a per emitter segment table, which the pool design
	// deliberately does not have (docs/design/emission-pool.md section 6.5).

	// Pass 2: draw one camera facing quad per particle. The quad corners come from
	// SV_VertexID and the particle from SV_InstanceID, which indexes either the
	// compact list or the particle buffer itself, so neither a vertex buffer nor an
	// index buffer is bound.
	{
		profiler->BeginPass("GPUParticles::Render");

		// Use the viewport the scene was rasterised with, NOT a full screen one
		// built from the main texture. If the game renders into a sub rect
		// (dynamic resolution), a full screen viewport maps NDC differently from
		// the scene and shifts every particle by that difference.
		//
		// When the draw runs in the post processing pass, the viewport the engine
		// has set up by then belongs to whatever the engine did last - the
		// volumetric lighting pass runs at half resolution - so the scene's own
		// viewport is the one that goes with the scene the particles are drawn
		// into. It was captured at the end of the deferred pass for that reason.
		D3D11_VIEWPORT viewport{};
		bool haveViewport = false;
		if (drawGate.HasViewport() && globals::state && drawGate.CapturedFrame() == globals::state->frameCount) {
			const auto& captured = drawGate.Viewport();
			if (captured.IsUsable()) {
				viewport = D3D11_VIEWPORT{ captured.x, captured.y, captured.width, captured.height, captured.minDepth, captured.maxDepth };
				haveViewport = true;
			}
		}
		if (!haveViewport) {
			UINT viewportCount = 1;
			context->RSGetViewports(&viewportCount, &viewport);
			haveViewport = viewportCount > 0 && viewport.Width > 0.0f && viewport.Height > 0.0f;
		}
		if (!haveViewport) {
			D3D11_TEXTURE2D_DESC mainTextureDesc{};
			main.texture->GetDesc(&mainTextureDesc);
			viewport = D3D11_VIEWPORT{ 0.0f, 0.0f, static_cast<float>(mainTextureDesc.Width), static_cast<float>(mainTextureDesc.Height), 0.0f, 1.0f };
		}

		// TEMP DIAGNOSTIC (docs/particle-emission-pool.md section 17, probe I5 - PLAN.md section
		// 31.3's grid, live again): locate the particle cluster on
		// screen without an external capture tool. kMAIN is the same target the deferred
		// composite writes the finished scene into, and the draw below is additive, so
		// reading kMAIN once just before the draw and once just after it, then
		// subtracting, leaves the particle contribution alone. The brightest difference
		// cell is where the cluster actually rasterised. One grid is printed per 30th
		// frame: capture at one camera heading, orbit, capture again. A cluster that
		// walks across the grid is world anchored; one that keeps the same cell is still
		// glued to the camera / frustum.
		constexpr uint32_t kDiagGW = 24;
		constexpr uint32_t kDiagGH = 14;
		float diagBefore[kDiagGH][kDiagGW] = {};
		float diagAfter[kDiagGH][kDiagGW] = {};
		auto diagReadGrid = [&](float (&a_grid)[kDiagGH][kDiagGW]) {
			auto* diagDevice = globals::d3d::device;
			auto* diagContext = globals::d3d::context;
			D3D11_TEXTURE2D_DESC diagSrcDesc{};
			main.texture->GetDesc(&diagSrcDesc);
			// A multisampled texture cannot be mapped, so resolve it into a single
			// sampled mirror first and read that instead.
			ID3D11Texture2D* diagSingle = nullptr;
			ID3D11Texture2D* diagSource = main.texture;
			if (diagSrcDesc.SampleDesc.Count > 1) {
				D3D11_TEXTURE2D_DESC diagResolveDesc = diagSrcDesc;
				diagResolveDesc.SampleDesc.Count = 1;
				diagResolveDesc.SampleDesc.Quality = 0;
				diagResolveDesc.Usage = D3D11_USAGE_DEFAULT;
				diagResolveDesc.BindFlags = 0;
				diagResolveDesc.CPUAccessFlags = 0;
				diagResolveDesc.MiscFlags = 0;
				if (FAILED(diagDevice->CreateTexture2D(&diagResolveDesc, nullptr, &diagSingle)) || !diagSingle)
					return;
				diagContext->ResolveSubresource(diagSingle, 0, main.texture, 0, diagSrcDesc.Format);
				diagSource = diagSingle;
			}
			D3D11_TEXTURE2D_DESC diagStageDesc = diagSrcDesc;
			diagStageDesc.SampleDesc.Count = 1;
			diagStageDesc.SampleDesc.Quality = 0;
			diagStageDesc.Usage = D3D11_USAGE_STAGING;
			diagStageDesc.BindFlags = 0;
			diagStageDesc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
			diagStageDesc.MiscFlags = 0;
			ID3D11Texture2D* diagStaging = nullptr;
			if (SUCCEEDED(diagDevice->CreateTexture2D(&diagStageDesc, nullptr, &diagStaging)) && diagStaging) {
				diagContext->CopyResource(diagStaging, diagSource);
				D3D11_MAPPED_SUBRESOURCE diagMapped{};
				if (SUCCEEDED(diagContext->Map(diagStaging, 0, D3D11_MAP_READ, 0, &diagMapped))) {
					const uint8_t* diagBase = static_cast<const uint8_t*>(diagMapped.pData);
					const uint32_t diagWidth = diagSrcDesc.Width;
					const uint32_t diagHeight = diagSrcDesc.Height;
					for (uint32_t diagY = 0; diagY < diagHeight; ++diagY) {
						const uint8_t* diagRow = diagBase + static_cast<size_t>(diagY) * diagMapped.RowPitch;
						const uint32_t diagGY = std::min(kDiagGH - 1, diagY * kDiagGH / diagHeight);
						for (uint32_t diagX = 0; diagX < diagWidth; ++diagX) {
							// Monotonic brightness proxy: for every packed float format the
							// stored bit pattern grows with the value, so summing the raw
							// channels ranks pixels by luminance, which is all the diff needs.
							float diagLum = 0.0f;
							if (diagSrcDesc.Format == DXGI_FORMAT_R11G11B10_FLOAT) {
								const uint32_t diagWord = reinterpret_cast<const uint32_t*>(diagRow)[diagX];
								diagLum = static_cast<float>(diagWord & 0x7FF) + static_cast<float>((diagWord >> 11) & 0x7FF) + static_cast<float>((diagWord >> 22) & 0x3FF);
							} else if (diagSrcDesc.Format == DXGI_FORMAT_R16G16B16A16_FLOAT || diagSrcDesc.Format == DXGI_FORMAT_R16G16B16A16_UNORM) {
								const uint16_t* diagHalf = reinterpret_cast<const uint16_t*>(diagRow) + static_cast<size_t>(diagX) * 4;
								diagLum = static_cast<float>(diagHalf[0]) + static_cast<float>(diagHalf[1]) + static_cast<float>(diagHalf[2]);
							} else {
								const uint8_t* diagByte = diagRow + static_cast<size_t>(diagX) * 4;
								diagLum = static_cast<float>(diagByte[0]) + static_cast<float>(diagByte[1]) + static_cast<float>(diagByte[2]);
							}
							const uint32_t diagGX = std::min(kDiagGW - 1, diagX * kDiagGW / diagWidth);
							if (diagLum > a_grid[diagGY][diagGX])
								a_grid[diagGY][diagGX] = diagLum;
						}
					}
					diagContext->Unmap(diagStaging, 0);
				}
				diagStaging->Release();
			}
			if (diagSingle)
				diagSingle->Release();
		};

		if (measureFrame)
			diagReadGrid(diagBefore);

		// Depth occlusion (docs/particle-emission-pool.md section 16.3). The sprites are tested
		// against the scene's own depth buffer by the hardware, per pixel, so geometry standing
		// in front of a particle hides exactly the pixels it covers, and a particle half behind
		// a column is cut along the column's contour. Deciding in the pixel shader and
		// discarding instead was rejected: it forfeits early depth rejection and still leaves
		// the sprite in this pass's depth buffer, and it cannot express the per pixel cut any
		// better than the fixed function test does.
		//
		// The decision is per emitter ([Emitter] DepthTest: Inherit follows the panel's master
		// toggle, On / Off override it), so the depth *state* is swapped inside the loop below;
		// the view is bound once here, and only when some emitter actually asked for occlusion.
		bool anyEmitterOccluded = false;
		bool hasVolumeRequests = false;
		for (const auto& definition : emitters) {
			anyEmitterOccluded = anyEmitterOccluded || EmitterOccluded(definition);
			hasVolumeRequests = hasVolumeRequests || (definition.volume && definition.quota > 0);
			if (definition.volume && definition.quota > 0) ++volumeVisibilityAttempt.requests;
		}
		auto spriteDepthDecision = GPUParticlesVolume::DecideSpriteDepth(volumeVisibilityTests, false, hasVolumeRequests);
		volumeVisibilityAttempt.spriteMismatch = false;

		// Clamped rather than trusted: the settings file is hand editable, and this value is
		// also the index into occludeDepthStates.
		const int depthFuncIndex = std::clamp(settings.DepthFuncMode, 0, 1);
		ID3D11DepthStencilView* mainDSV = nullptr;
		if (anyEmitterOccluded) {
			// The comparison is a probe, so the states are rebuilt when it moved. A failure is
			// not fatal: the frame draws its particles without occlusion instead of losing them.
			if (depthStateFunc != depthFuncIndex || !occludeDepthStates[0] || !occludeDepthStates[1]) {
				try {
					EnsureDepthStates();
				} catch (const std::exception& e) {
					logger::error("[GPU Particles] Depth state rebuild failed ({}); drawing without depth occlusion this frame", e.what());
				}
			}
			if (occludeDepthStates[depthFuncIndex])
				mainDSV = renderer->GetDepthStencilData().depthStencils[RE::RENDER_TARGETS_DEPTHSTENCIL::kMAIN].views[0];
		}

		// The depth stencil view has to match the render target it is bound
		// beside: D3D11 requires the same dimensions and the same sample count,
		// and a view that does not match is undefined behaviour rather than an
		// error the driver would report. The draw now happens in the post
		// processing pass, where the render target and the depth buffer are not
		// guaranteed to have been resized together, so the pair is checked
		// here.
		//
		// A mismatch does NOT fall back to drawing without the depth test: the
		// particles would then be drawn straight through the geometry, which is
		// the one thing the depth test is there to prevent. The frame's render
		// is skipped instead. The simulation that already ran stays - it is not
		// what the mismatch is about.
		if (mainDSV && main.texture) {
			ID3D11Resource* depthResource = nullptr;
			ID3D11Resource* targetResource = nullptr;
			mainDSV->GetResource(&depthResource);
			main.RTV->GetResource(&targetResource);
			bool compatible = false;
			if (depthResource && targetResource) {
				ID3D11Texture2D* depthTexture = nullptr;
				ID3D11Texture2D* targetTexture = nullptr;
				if (SUCCEEDED(depthResource->QueryInterface(__uuidof(ID3D11Texture2D), reinterpret_cast<void**>(&depthTexture))) &&
					SUCCEEDED(targetResource->QueryInterface(__uuidof(ID3D11Texture2D), reinterpret_cast<void**>(&targetTexture)))) {
					D3D11_TEXTURE2D_DESC depthDesc{};
					D3D11_TEXTURE2D_DESC targetDesc{};
					depthTexture->GetDesc(&depthDesc);
					targetTexture->GetDesc(&targetDesc);

					// The views themselves: a render target view has to be a 2D one
					// on the first mip, and the depth view has to be a 2D one on the
					// first mip too, or the two describe different things.
					D3D11_RENDER_TARGET_VIEW_DESC rtvDesc{};
					D3D11_DEPTH_STENCIL_VIEW_DESC dsvDesc{};
					main.RTV->GetDesc(&rtvDesc);
					mainDSV->GetDesc(&dsvDesc);

					compatible = depthDesc.Width == targetDesc.Width &&
					             depthDesc.Height == targetDesc.Height &&
					             depthDesc.SampleDesc.Count == targetDesc.SampleDesc.Count &&
					             depthDesc.SampleDesc.Quality == targetDesc.SampleDesc.Quality &&
					             rtvDesc.ViewDimension == D3D11_RTV_DIMENSION_TEXTURE2D &&
					             rtvDesc.Texture2D.MipSlice == 0 &&
					             dsvDesc.ViewDimension == D3D11_DSV_DIMENSION_TEXTURE2D &&
					             dsvDesc.Texture2D.MipSlice == 0;
				}
				if (depthTexture)
					depthTexture->Release();
				if (targetTexture)
					targetTexture->Release();
			}
			if (depthResource)
				depthResource->Release();
			if (targetResource)
				targetResource->Release();
			if (!compatible) {
				// Once per transition, not once per frame: the message describes a
				// configuration, and a configuration does not change from one
				// frame to the next.
				if (!depthIncompatibleLogged) {
					depthIncompatibleLogged = true;
					logger::warn("[GPU Particles] The depth buffer does not match the main render target; the particles are not drawn this frame");
				}
				volumeVisibilityAttempt.spriteMismatch = true;
				spriteDepthDecision = GPUParticlesVolume::DecideSpriteDepth(volumeVisibilityTests, true, hasVolumeRequests);
				if (!spriteDepthDecision.continueDraw) {
					profiler->EndPass();
					return;
				}
				// Volume-only continuation: never bind the incompatible DSV or draw sprites.
				if (!spriteDepthDecision.bindDepth) mainDSV = nullptr;
			}
			// The pair matches again, so the next mismatch is a new transition and
			// has to be reported again.
			if (compatible) depthIncompatibleLogged = false;
		}

		if (mainDSV && !depthDiagnosticsLogged) {
			// One line for the whole session. None of these can be seen from the outside, and
			// one of them is genuinely subtle: D3D11 does not allow a texture to be a depth
			// stencil view and a shader resource at the same time, and it resolves that by
			// unbinding the SRV. The soft particle fade reads the scene depth through the SRV
			// the deferred chain published (SharedData::DepthTexture, register t17), so if that
			// SRV is a view of the same texture as this stencil view, binding the view above
			// dropped it and the fade reads a null slot for this frame. Which of the two it is
			// depends on the load order - with Terrain Blending on, t17 is its own 16 bit depth
			// copy and there is no conflict at all - so it is reported instead of assumed. See
			// docs/particle-emission-pool.md section 16.4.
			depthDiagnosticsLogged = true;
			ID3D11ShaderResourceView* sceneDepthSRV = Util::GetCurrentSceneDepthSRV(true);
			ID3D11Resource* dsvResource = nullptr;
			ID3D11Resource* srvResource = nullptr;
			mainDSV->GetResource(&dsvResource);
			if (sceneDepthSRV)
				sceneDepthSRV->GetResource(&srvResource);
			const bool sameResource = dsvResource && srvResource && dsvResource == srvResource;
			logger::info("[GPU Particles] Depth occlusion: dsv={} depthStates={} comparison={} softUV={} t17={} t17IsSameResource={}",
				static_cast<const void*>(mainDSV),
				occludeDepthStates[0] && occludeDepthStates[1],
				depthFuncIndex == static_cast<int>(DepthFunc::LessEqual) ? "LessEqual" : "GreaterEqual",
				settings.SoftParticleUVPath == static_cast<int>(SoftParticleUV::PositionCS) ? "positionCS" : "viewToUV",
				static_cast<const void*>(sceneDepthSRV),
				sameResource);
			if (sameResource)
				logger::warn("[GPU Particles] The main depth buffer is both the occlusion DSV and the t17 depth SRV: the soft particle fade reads a null slot while occlusion is on. Turn Terrain Blending on (its 16 bit depth copy removes the conflict) or set Softness = 0.");
			if (dsvResource)
				dsvResource->Release();
			if (srvResource)
				srvResource->Release();
		}

		// What an emitter that is not occluded gets while the depth view above is bound. It has
		// to be the explicit "no test, no write" state rather than nullptr: a null state means
		// the D3D11 default one, which has depth testing enabled and would hide every
		// [Emitter] DepthTest = Off emitter behind geometry anyway - and write particle depths
		// into the scene buffer for the passes after this one. Only when no view was bound at
		// all is the null state the same thing.
		ID3D11DepthStencilState* noDepthState = mainDSV ? noDepthTestState.get() : nullptr;

		ID3D11RenderTargetView* renderTargets[] = { main.RTV, motionTarget };
		context->OMSetRenderTargets(motionTarget ? 2u : 1u, renderTargets, mainDSV);
		if (lightProxyDebugMode != 0u) {
			constexpr float kDebugBlack[4] = { 0.0f, 0.0f, 0.0f, 1.0f };
			context->ClearRenderTargetView(main.RTV, kDebugBlack);
		}

		// Clip probe (see kClipProbeWords). Cleared before the draw and bound as output merger UAVs at
		// slots 1 and 2, which is where RenderPS.hlsl publishes one fragment's view space position. The
		// screen-space probe cannot resolve better than a hundred pixels per cell, so this is the only
		// way to tell a small projection error from an exact one. It lives in the pixel stage because
		// D3D11 exposes no vertex stage UAV slot. The payload is cleared to a NaN sentinel rather than
		// to zero, so a missing write is distinguishable from a published zero; the flag says whether
		// any fragment ran at all.
		//
		// Only on the frames the probe variant is actually bound: the shipping pixel shader does not
		// declare these UAVs at all, and a pixel shader that writes to a UAV costs the pass its
		// early-Z rejection (docs/issues/performance.md).
		if (clipProbeActive && clipProbeBuffer && clipProbeBuffer->uav && clipProbeFlagBuffer && clipProbeFlagBuffer->uav) {
			const UINT clipProbeSentinel[kClipProbeWords] = { 0x7FC00000u, 0x7FC00000u, 0x7FC00000u, 0x7FC00000u };
			context->ClearUnorderedAccessViewUint(clipProbeBuffer->uav.get(), clipProbeSentinel);
			const UINT clipProbeFlagZero[kClipProbeFlagWords] = {};
			context->ClearUnorderedAccessViewUint(clipProbeFlagBuffer->uav.get(), clipProbeFlagZero);
		}
		context->RSSetViewports(1, &viewport);

		// Defaults for the loop below: each emitter overrides the blend state, and the
		// sprite shader that goes with it, from its own BlendMode.
		context->OMSetBlendState(additiveDrawBlend, nullptr, 0xFFFFFFFF);
		// Both supported modes are order independent, so no particle sort and no depth write is
		// needed for them to composite correctly. Occlusion is the one thing here that does read
		// depth, and it is per emitter: the loop below swaps this state per emitter (see
		// noDepthState above).
		context->OMSetDepthStencilState(noDepthState, 0);

		context->IASetInputLayout(nullptr);
		context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);

		// Additive is the default here; each emitter overrides it (and the pixel shader
		// that has to go with it) at the top of the draw loop below. The plain sprite
		// shader is the additive one - its fade scales the brightness - and the clip
		// probe variant is the same sprite maths with the probe's UAV writes compiled in.
		context->PSSetShader(clipProbeActive ? renderPSProbe.get() : renderPS.get(), nullptr, 0);

		// The vertex shader is bound per emitter inside the loop below: with culling on it
		// is the compacted list variant (and the visible list has to be re-bound after
		// this emitter's cull), otherwise the full range variant. Nothing in this block
		// depends on that choice.

		// The vertex stage reads no engine per frame data at all any more: RenderVS.hlsl projects
		// with the matrices in our own per frame block (b1) and the position in the same block,
		// so the draw is independent of whatever the engine left in register(b12). The pixel
		// stage uses the engine b12 for verified scene fog and the native motion helper.
		// The bindings below supply that buffer explicitly rather than reading a previous pass's slot.
		// Capture only now: point compute precedes the published pixel consumption window.
		const auto lightingInputs = ParticleLighting::CapturePixelInputs(context, lightingFrame);
		ParticleLighting::PixelBindings lightingBindings(context, lightingInputs);
		struct FogViewScope {
			ID3D11DeviceContext* context;
			winrt::com_ptr<ID3D11ShaderResourceView> saved;
			explicit FogViewScope(ID3D11DeviceContext* c) : context(c) { context->PSGetShaderResources(19, 1, saved.put()); }
			~FogViewScope() { auto* view = saved.get(); context->PSSetShaderResources(19, 1, &view); }
		} fogViewScope(context);
		globals::features::exponentialHeightFog.BindIntegratedLightScatteringForMainView(context,
			cameraResolvedThisFrame && volumeCameraMirrorValid ? lightingInputs.constants[2].Get() : nullptr, uploadedCameraPos);

		// The per emitter data the draws read: the curves, the sprite's slice and the
		// soft particle distances. The grouped draw has no per emitter constant buffer
		// to bind, so it looks them up in this buffer by the index the particle
		// carries.
		//
		// The shadow strength travels with it: it is 1 only while the shadow map and
		// the directional shadow data are both there, so a frame without them leaves
		// the particles unshadowed instead of reading a shadow that is not there.
		//
		// The same answer is kept for the panel: the shadow diagnostic draws magenta
		// when the shadow is not there, and the panel says which of the three things
		// it needs is missing.
		lastFrameShadowAvailability = ShadowAvailabilityOf(lightingFrame.directionalShadow);
		UploadEmitterRenderData(lightingFrame);
		const bool wantTransparentPoint = LegacyWantsPointLighting() || MeshWantsPointLighting();
		const bool frozenOk = PrepareFrozenPointInputs(lightingFrame, wantTransparentPoint, true);
		lastLightingFrame = lightingFrame; // CPU verdicts only; COM references end with this scope.

		bool wantsSceneProxy = false;
		bool wantsParticleProxy = false;
		const auto accumulateProxyDemand = [&](uint32_t globalInstanceId, RenderMode mode, uint32_t entries, float litAmount, uint32_t policy, uint32_t mask, bool emitsLight, uint32_t cacheMode) {
			if (mode == RenderMode::Volume || mode == RenderMode::Mesh || !entries || litAmount <= 0.0f) return;
			if (globalInstanceId < instanceLocalAtlasSlotPlusOne.size() && instanceLocalAtlasSlotPlusOne[globalInstanceId] > 0u) return;
			if ((mask & 0x01u) != 0u) wantsSceneProxy = true;
			const bool routeToVS =
				(policy != 2u) &&
				((cacheMode == 2u && (mask & ~0x01u) != 0u) ||
				 (policy == 0u && emitsLight) ||
				 ((mask & ~0x03u) != 0u));
			if (!routeToVS && policy != 2u && (mask & 0x02u) != 0u) wantsParticleProxy = true;
		};
		for (uint32_t ei = 0; ei < static_cast<uint32_t>(emitters.size()); ++ei) {
			const auto& e = emitters[ei];
			accumulateProxyDemand(ei, e.renderMode, EmitterSortEntryCount(e), e.litAmount,
				e.sceneLight.receiveParticleLights, e.sceneLight.receiveLightMask,
				e.sceneLight.emitLight, e.sceneLight.lightCacheMode);
		}
		for (const auto& p : dynamicRenderParticipants) {
			const uint32_t entries = p.renderMode == static_cast<uint32_t>(RenderMode::Ribbon) ? p.ribbonEntries : p.quota;
			accumulateProxyDemand(p.globalInstanceId, static_cast<RenderMode>(p.renderMode), entries, p.litAmount,
				p.receiveParticleLights, p.receiveLightMask,
				p.emitsLight, p.lightCacheMode);
		}
		const auto& llfSnapshot = globals::features::lightLimitFix.particleSnapshot;
		const bool hasActiveParticleLights = frozenOk && sceneLightInject.valid &&
			sceneLightInject.lastFrame == lightingFrame.frame &&
			pointLighting.frozen.maxGpuClustered > pointLighting.frozen.clusteredCount;

		GPUParticlesLightProxy::BakeInput bakeInput{};
		if (frozenOk) {
			const auto& f = pointLighting.frozen;
			bakeInput.frame = f.frame;
			bakeInput.view = f.view;
			bakeInput.projection = f.projection;
			bakeInput.invViewProj = f.invViewProj;
			bakeInput.camera = f.camera;
			bakeInput.depth = f.depth;
			std::copy_n(f.clusterSize, 3, bakeInput.clusterSize);
			bakeInput.clusteredCount = f.clusteredCount;
			bakeInput.maxGpuClustered = f.maxGpuClustered;
			bakeInput.ownerCapacity = f.ownerCapacity;
			bakeInput.pointConstants = f.constants;
			bakeInput.clusterCamera = f.clusterCamera;
			bakeInput.srvs = f.srvs;
			bakeInput.sampler = f.sampler;
		} else {
			bakeInput.clusteredCount = llfSnapshot.clusteredCount;
		}
		if (globals::features::linearLighting.loaded && globals::features::linearLighting.settings.enableLinearLighting) {
			bakeInput.enableLinearLighting = 1u;
			bakeInput.lightGamma = globals::features::linearLighting.settings.lightGamma;
			bakeInput.pointLightMult = globals::features::linearLighting.settings.pointLightMult;
		}
		bakeInput.sceneTemporalWeight = settings.SceneProxyTemporalWeight;
		bakeInput.debugMode = lightProxyDebugMode;
		const auto bakeResult = lightProxy.Bake(
			globals::d3d::device,
			context,
			bakeInput,
			frozenOk && wantsSceneProxy,
			frozenOk && wantsParticleProxy,
			globals::features::inverseSquareLighting.loaded,
			hasActiveParticleLights,
			frozenOk ? std::span<const GPUParticlesLightProxy::LocalAtlasSlotInput>(frameLocalAtlasSlots) : std::span<const GPUParticlesLightProxy::LocalAtlasSlotInput>{});

		ID3D11Buffer* proxyCB = lightProxy.SampleConstantsCB();
		context->VSSetConstantBuffers(9, 1, &proxyCB);
		context->PSSetConstantBuffers(9, 1, &proxyCB);
		ID3D11ShaderResourceView* vsSegCViews[3]{
			frozenOk ? pointLighting.frozen.srvs[0] : nullptr,
			frozenOk ? pointLighting.frozen.srvs[8] : nullptr,
			frozenOk ? pointLighting.frozen.srvs[7] : nullptr
		};
		context->VSSetShaderResources(16, 3, vsSegCViews);
		const auto proxySrvs = lightProxy.ProxySRVs();
		const auto localAtlasSrvs = lightProxy.LocalAtlasSRVs();
		ID3D11ShaderResourceView* psProxyViews[4]{
			bakeResult.sceneValid ? proxySrvs[0] : nullptr,
			bakeResult.sceneValid ? proxySrvs[1] : nullptr,
			bakeResult.particleValid ? proxySrvs[2] : nullptr,
			bakeResult.particleValid ? proxySrvs[3] : nullptr
		};
		context->PSSetShaderResources(24, 4, psProxyViews);
		ID3D11ShaderResourceView* psLocalAtlasViews[3]{
			bakeResult.localAtlasValid ? localAtlasSrvs[0] : nullptr,
			bakeResult.localAtlasValid ? localAtlasSrvs[1] : nullptr,
			bakeResult.localAtlasValid ? localAtlasSrvs[2] : nullptr
		};
		context->PSSetShaderResources(47, 3, psLocalAtlasViews);

		// Keep the existing RGB transport to the sprite/Cross VS and Ribbon endpoint interpolation
		// for T5 screen-space bounce (direct light now travels through the dual-bucket 3D proxy / Seg C VS).
		ID3D11ShaderResourceView* pointResult = nullptr;
		std::optional<GPUParticlesScreenSpaceBounce::ScopedRibbonIrradiance> ribbonBounce;
		if (settings.EnableScreenSpaceBounce && haveViewport && viewport.TopLeftX == 0 && viewport.TopLeftY == 0) {
			const auto bounce = EvaluateScreenSpaceBounce(main.texture, nullptr);
			if (bounce.centers) {
				pointResult = bounce.centers;
			}
			if (bounce.endpoints)
				ribbonBounce.emplace(ribbonConsumer.points, screenSpaceBounce.endpoints, ribbonConsumer.pointReady);
		}
		context->VSSetShaderResources(3, 1, &pointResult);
		// Stage A: collect shape admissions and build renderGroups once (frozen for all consumers).
		RibbonFrameState publishedRibbon{};
		const bool ribbonEligible = ribbonConsumer.available && globals::state &&
			QueryRibbonFrameState(globals::state->frameCount, publishedRibbon) &&
			ribbonConsumer.generation == publishedRibbon.resourceGeneration;
		ribbonConsumer.ready = ribbonEligible;
		const bool meshEligible = meshRuntime && meshRuntime->committed && globals::state &&
			!(meshRuntime->groupsAttempt == globals::state->frameCount && !meshRuntime->sortPacketsReady);
		if (meshRuntime) meshRuntime->groupAdmission = meshEligible;
		BuildRenderGroups();

		// Stage B: bind each admitted consumer read-only against the frozen renderGroups.
		const bool meshGroupsReady = meshEligible ? PrepareMeshGroups() : false;
		const bool ribbonDrawReady = ribbonEligible ? PrepareRibbonDraws() : false;
		if (ribbonEligible && !ribbonDrawReady && meshGroupsReady && meshRuntime && meshRuntime->groupAdmission) {
			if (!PrepareMeshSortPackets()) {
				meshRuntime->groupAdmission = false;
				meshRuntime->sortPacketsReady = false;
				BuildRenderGroups();
			}
		}
		const bool crossDrawReady = PrepareCrossDraws();

		// The anchor probe measures the SAME input, so the frame's answer
		// applies to it too: with no shadow input there is nothing to measure,
		// and the panel must not keep an older valid reading on screen as if
		// it were current.
		if (lastFrameShadowAvailability != ShadowAvailability::Available) {
			shadowAnchorDiagnostics.haveValues = false;
		}

		// The sort is what makes the alpha modes usable. A missing sort - the shaders
		// failed to compile, the buffers are gone, or the panel's switch is off -
		// falls back to additive rather than dropping the emitters from the frame:
		// additive is wrong for a smoke sprite, but it is stable, and an emitter that
		// flickers is worse than one that is too bright.
		//
		// The biggest group of this frame is what the sort buffers have to be able
		// to hold, so it goes into the check: a rebuild that failed leaves the
		// previous (smaller) buffers in place, and drawing a group from a list that
		// is too short would have the vertex shader read past its end.
		uint32_t maxGroupEntries = 0;
		for (const auto& group : renderGroups)
			maxGroupEntries = std::max(maxGroupEntries, group.totalEntries);

		if (maxGroupEntries > sortCapacity && maxGroupEntries <= kMaxSortPrimitives) {
			try {
				CreateSortResources();
			} catch (const std::exception& e) {
				logger::warn("[GPU Particles] Dynamic sort resource grow failed ({}); falling back to unsorted draw", e.what());
			}
		}

		const bool sortReady = settings.DepthSort && renderVSSorted && renderPS && premultipliedBlendState &&
			sortBuildCS && sortHistogramCS && sortScanCS && sortScatterCS &&
			emitterRenderDataBuffer && emitterTextureArray &&
			SortResourcesUsable(maxGroupEntries);

		if (!sortReady && !sortFallbackReported) {
			sortFallbackReported = true;
			logger::warn(
				"[GPU Particles] The depth sort is unavailable ({}); detail: depthSort={} vsSorted={} ps={} pmaBlend={} cs=[{},{},{},{}] rdBuf={} texArr={} usable={} (cap={} need={} groups={}); the alpha and premultiplied emitters are drawn additively instead",
				!settings.DepthSort ? "the panel's Depth Sort switch is off" : "the sort shaders, buffers or blend state are missing",
				settings.DepthSort,
				static_cast<bool>(renderVSSorted),
				static_cast<bool>(renderPS),
				static_cast<bool>(premultipliedBlendState),
				static_cast<bool>(sortBuildCS),
				static_cast<bool>(sortHistogramCS),
				static_cast<bool>(sortScanCS),
				static_cast<bool>(sortScatterCS),
				static_cast<bool>(emitterRenderDataBuffer),
				static_cast<bool>(emitterTextureArray),
				SortResourcesUsable(maxGroupEntries),
				sortCapacity,
				maxGroupEntries,
				renderGroups.size());
		}

		// Omit only emitters actually admitted to the sorted draw from the additive pass.
		std::vector<bool> sortedEmitters(emitters.size(), false);
		if (sortReady) {
			for (const auto& group : renderGroups)
				for (uint32_t emitterIndex : group.emitters)
					sortedEmitters[emitterIndex] = true;
		}

		// The sprite and the per emitter table, bound once: both draws read them the
		// same way. The pixel shader branches on the slice number before it samples,
		// so an emitter without a sprite never reads the array.
		ID3D11ShaderResourceView* spriteViews[] = { emitterTextureArray ? emitterTextureArray->srv.get() : nullptr };
		context->PSSetShaderResources(0, 1, spriteViews);
		ID3D11ShaderResourceView* renderDataViews[] = { emitterRenderDataBuffer ? emitterRenderDataBuffer->srv.get() : nullptr };
		context->PSSetShaderResources(1, 1, renderDataViews);
		context->VSSetShaderResources(2, 1, renderDataViews);
		ID3D11ShaderResourceView* materialViews[4]{};
		for (size_t usage = 0; usage < materialTextureArrays.size(); ++usage)
			materialViews[usage] = materialTextureArrays[usage] ? materialTextureArrays[usage]->srv.get() : nullptr;
		GPUParticlesMaterial::PixelBindings materialBindings(context, materialViews);

		// The sprite sampler RenderPS.hlsl reads at s1. The slot is saved and put back
		// at the end of this pass, because the state backup this feature draws inside
		// only covers the pixel shader's sampler 0 (docs/issues/texture-array.md).
		ScopedPixelSamplerSlot spriteSamplerSlot(context, 1);
		ID3D11SamplerState* spriteSampler = linearClampSampler.get();
		context->PSSetSamplers(1, 1, &spriteSampler);

		// Clip probe: RenderPS.hlsl publishes one fragment's view space position (OM UAV slots 1
		// and 2), so the number that comes back is the shader's own output rather than something
		// inverted from a screen position afterwards. Only the probe variant of the pixel shader
		// declares these UAVs, so they are only bound on the frames it is bound.
		if (clipProbeActive && clipProbeBuffer && clipProbeBuffer->uav && clipProbeFlagBuffer && clipProbeFlagBuffer->uav) {
			ID3D11UnorderedAccessView* probeViews[] = { clipProbeBuffer->uav.get(), clipProbeFlagBuffer->uav.get() };
			context->OMSetRenderTargetsAndUnorderedAccessViews(D3D11_KEEP_RENDER_TARGETS_AND_DEPTH_STENCIL, nullptr, nullptr, 1, 2, probeViews, nullptr);
		}

		// The two constant buffers every draw of this pass reads: the per emitter
		// block (b0) and the per frame block (b1). They are bound ONCE here, before
		// any draw of this pass, because the two draw paths below are independent
		// of each other and neither may depend on the other having run first.
		//
		// The binding used to happen inside the additive emitter loop, and the
		// grouped draw below relied on it: an all-alpha (or all-premultiplied)
		// configuration never entered the additive loop's body at all, so the
		// group drew with whatever the engine had left in those slots. The per
		// frame block is what the vertex shader projects with
		// (GPUParticles_CameraView / CameraProj / CameraPosAdjust) and what the
		// pixel shader reads its flags from, so the group projected with foreign
		// matrices and the particles landed nowhere
		// (docs/issues/deferred-state-backup.md).
		//
		// The per emitter block's CONTENT is per emitter: the loops below
		// republish it with emitterCB->Update(), which maps the same buffer, so
		// the binding made here stays valid for every emitter that follows.
		ID3D11Buffer* renderConstantBuffers[] = { emitterCB->CB(), perFrameCB->CB() };
		context->VSSetConstantBuffers(0, 2, renderConstantBuffers);
		// The pixel shader reads the soft particle UV probe out of the per frame
		// block's spare dword. D3D11ScopedPostFxBackup restores pixel shader
		// constant buffers 0..1 and shader resource view 0 afterwards, so none of
		// these bindings has to be undone by hand.
		context->PSSetConstantBuffers(0, 2, renderConstantBuffers);

		// Opaque surfaces have already joined native Lighting/GBuffer and main depth.
		// This late window remains exclusively the original transparent consumers.

		// The additive emitters first, one draw each, in the same load order the pool
		// was partitioned in. They are order independent, so they need neither a sort
		// nor a group.
		//
		// StartInstanceLocation is deliberately left at 0: per D3D semantics it does
		// NOT raise SV_InstanceID's start value, so passing the emitter's slotBase
		// here made every draw read emitter 0's slots (proven in game - three offset
		// draws all rendered emitter 0). RenderVS.hlsl instead lifts SV_InstanceID
		// into the pool by adding this emitter's slotBase itself, which it already
		// receives in the emitter block. Slot 0 is the emitter block RenderVS.hlsl
		// reads; slot 1 is the per frame block RenderVS.hlsl takes its camera
		// position from (b1).
		//
		// The cull pass and its per emitter "Visible after cull" readback are disabled
		// (docs/design/culling-indirect.md section 20.16), so every emitter below draws its
		// full slot range and no survivor count is collected.
		for (size_t emitterIndex = 0; emitterIndex < emitters.size(); ++emitterIndex) {
			if (sortedEmitters[emitterIndex])
				continue;
			const auto& definition = emitters[emitterIndex];
			if (definition.renderMode == RenderMode::Mesh) {
				if (definition.blendMode != BlendMode::Additive || !MeshReady(static_cast<uint32_t>(emitterIndex))) continue;
				RenderGroup group; group.occlude = EmitterOccluded(definition);
				group.emitters.push_back(static_cast<uint32_t>(emitterIndex)); group.totalEntries = definition.quota; group.hasMesh = true;
				group.meshTriangles = uint64_t(definition.quota) * meshRuntime->drawRows[emitterIndex].y;
				context->OMSetBlendState(additiveDrawBlend, nullptr, 0xFFFFFFFF);
				context->OMSetDepthStencilState(group.occlude && mainDSV ? occludeDepthStates[depthFuncIndex].get() : noDepthState, 0);
				if (spriteDepthDecision.drawSprites) DrawMeshGroup(group, false, lightingFrame);
				continue;
			}
			if(definition.renderMode==RenderMode::Ribbon){
				if(!ribbonDrawReady || definition.blendMode!=BlendMode::Additive || definition.ribbonDense>=ribbonRuntime.flows.size())continue;
				const auto& data=ribbonRuntime.flows[definition.ribbonDense].data;uint32_t instances=0;
				if(!BindRibbonDraw(data.ranges.y*data.render.z,1,definition.ribbonDense,instances))continue;
				ID3D11ShaderResourceView* mainParticleView = particleBuffer ? particleBuffer->srv.get() : nullptr;
				context->VSSetShaderResources(0, 1, &mainParticleView);
				context->OMSetBlendState(additiveDrawBlend,nullptr,0xFFFFFFFF);
				context->OMSetDepthStencilState(EmitterOccluded(definition)&&mainDSV?occludeDepthStates[depthFuncIndex].get():noDepthState,0);
				context->VSSetShader(ribbonConsumer.vertex.get(),nullptr,0);context->PSSetShader(ribbonConsumer.pixel[clipProbeActive].get(),nullptr,0);
				ID3D11Buffer* constants=ribbonConsumer.emitters[emitterIndex]->CB();context->VSSetConstantBuffers(0,1,&constants);context->PSSetConstantBuffers(0,1,&constants);
				if(spriteDepthDecision.drawSprites)context->DrawInstanced(4,instances,0,0);
				continue;
			}
			// Unavailable Ribbon transparency never enters the old additive fallback.
			if (definition.renderMode == RenderMode::Volume || (definition.renderMode == RenderMode::CrossBillboard && !crossDrawReady))
				continue;
			const uint32_t quota = definition.quota;
			if (quota == 0)
				continue;

			// Both these emitters and the sorted path use the same premultiplied output.
			// The additive blend adds it without attenuating the destination.
			context->OMSetBlendState(additiveDrawBlend, nullptr, 0xFFFFFFFF);
			context->PSSetShader(clipProbeActive ? renderPSProbe.get() : renderPS.get(), nullptr, 0);

			// Occlusion follows the same per emitter rule as the blend state: swap
			// between the state that tests and the explicit "no test, no write" one
			// (noDepthState, not nullptr - see its note above). An emitter only ever
			// gets the testing state when the depth stencil view was actually
			// obtained, because a depth state without a view tests nothing anyway;
			// the conservative default says so out loud.
			context->OMSetDepthStencilState(EmitterOccluded(definition) && mainDSV ? occludeDepthStates[depthFuncIndex].get() : noDepthState, 0);

			// Rebuild the emitter block this draw reads. previousWorldPosition is this
			// frame's origin by now (the Emit/Simulate loop wrote it back), and the draw
			// reads nothing that depends on the spawn count, so 0 is fine here.
			if(ribbonConsumer.ready){ID3D11Buffer* constants=ribbonConsumer.emitters[emitterIndex]->CB();context->VSSetConstantBuffers(0,1,&constants);context->PSSetConstantBuffers(0,1,&constants);}
			else emitterCB->Update(BuildEmitterData(definition, definition.previousWorldPosition, static_cast<uint32_t>(emitterIndex), definition.slotBase, 0));

			// Pass 1.5 for THIS emitter: compact the slots of [slotBase, slotBase + quota)
			// that are alive and on screen. It has to run here rather than once over the
			// whole pool: the pool is hard partitioned, CullCS.hlsl takes the range from the
			// emitter block, the counter is cleared per emitter, and the count it publishes
			// is copied into the indirect argument block immediately before this emitter's
			// draw. The cull is also what keeps dead slots out of the vertex shader, which
			// the full range path cannot do.
			//
			// TEMP DISABLED (2026-10-18): the engine / CS already culls off screen particles,
			// so this pass bought nothing; enabling it also made the profiler's
			// Upscaling::EncodeTexture time appear to accumulate
			// (docs/design/culling-indirect.md section 20.16). Restore by deleting this
			// #if 0 / #endif pair, re-adding the cullParticles gate near the top of Draw() and
			// re-enabling the two shader compiles in CreateShaders().
#if 0
			if (cullParticles) {
				profiler->BeginPass("GPUParticles::Cull");

				// Reset the counter: InterlockedAdd advances it once per surviving particle,
				// so it ends up holding this emitter's visible list length.
				const UINT zeroInstanceCount[4] = { 0u, 0u, 0u, 0u };
				context->ClearUnorderedAccessViewUint(countBuffer->uav.get(), zeroInstanceCount);

				context->CSSetShader(cullCS.get(), nullptr, 0);

				// Slots 0 and 1 match the declarations in CullCS.hlsl: the counter, then the
				// compact list it fills.
				ID3D11UnorderedAccessView* cullViews[] = { countBuffer->uav.get(), visibleListBuffer->uav.get() };
				context->CSSetUnorderedAccessViews(0, 2, cullViews, nullptr);

				ID3D11ShaderResourceView* cullParticleViews[] = { particleBuffer->srv.get() };
				context->CSSetShaderResources(0, 1, cullParticleViews);

				ID3D11Buffer* cullConstantBuffers[] = { emitterCB->CB(), perFrameCB->CB() };
				context->CSSetConstantBuffers(0, 2, cullConstantBuffers);

				// CullCS.hlsl reads no register(b12): the camera position and the matrices its
				// planes come from are in our own b0 / b1 blocks, the same ones the vertex
				// shader projects with. Nothing has to be bound at slot 12 here.

				// One thread per slot of this emitter's quota. CullCS.hlsl lifts the thread id
				// into the pool with emitter.slotBase itself.
				context->Dispatch((quota + kThreadGroupSize - 1) / kThreadGroupSize, 1, 1);

				// Unbind before reading: a UAV cannot stay bound while the vertex shader reads
				// the list it produced, and the post FX backup does not cover compute stage
				// bindings, so this is done by hand.
				ID3D11UnorderedAccessView* nullCullViews[] = { nullptr, nullptr };
				context->CSSetUnorderedAccessViews(0, 2, nullCullViews, nullptr);
				ID3D11ShaderResourceView* nullCullParticleViews[] = { nullptr };
				context->CSSetShaderResources(0, 1, nullCullParticleViews);
				ID3D11Buffer* nullCullConstantBuffers[] = { nullptr, nullptr };
				context->CSSetConstantBuffers(0, 2, nullCullConstantBuffers);
				context->CSSetShader(nullptr, nullptr, 0);

				// Move the counter into the instance count slot of the indirect argument
				// block. The vertex count was seeded once (4) and stays put, so only the
				// second uint is copied.
				const D3D11_BOX countBox{ 0, 0, 0, sizeof(uint32_t), 1, 1 };
				context->CopySubresourceRegion(indirectArgsBuffer->resource.get(), 0, sizeof(uint32_t) * kInstanceCountIndex, 0, 0, countBuffer->resource.get(), 0, &countBox);

				// The panel's readback. It stalls the pipeline, so it only runs on frames
				// DrawSettings asked for; the count the draw itself uses was already
				// published above, so nothing here is on the draw's path.
				if (countStagingBuffer && readbackCounts) {
					context->CopyResource(countStagingBuffer->resource.get(), countBuffer->resource.get());
					D3D11_MAPPED_SUBRESOURCE countMapping{};
					if (SUCCEEDED(context->Map(countStagingBuffer->resource.get(), 0, D3D11_MAP_READ, 0, &countMapping))) {
						uint32_t visibleCount = 0;
						std::memcpy(&visibleCount, countMapping.pData, sizeof(uint32_t));
						context->Unmap(countStagingBuffer->resource.get(), 0);
						frameVisibleCount += visibleCount;
						frameVisibleCountValid = true;
					}
				}

				profiler->EndPass();
			}
#endif // TEMP DISABLED: per emitter cull pass, see docs/design/culling-indirect.md section 20.16

// The vertex shader for this emitter. Culling is disabled, so the full range
			// variant always draws; the compacted list variant and the visible list binding
			// are kept, commented, next to it.
//			if (cullParticles) {
//				context->VSSetShader(renderVSCulled.get(), nullptr, 0);
//				ID3D11ShaderResourceView* culledParticleViews[] = { particleBuffer->srv.get(), visibleListBuffer->srv.get() };
//				context->VSSetShaderResources(0, 2, culledParticleViews);
//			} else {
//				context->VSSetShader(renderVS.get(), nullptr, 0);
//				ID3D11ShaderResourceView* particleViews[] = { particleBuffer->srv.get() };
//				context->VSSetShaderResources(0, 1, particleViews);
//			}
			ribbonSlots->RestoreRasterizer();
			const bool crossGeometry = definition.renderMode == RenderMode::CrossBillboard;
			context->VSSetShader(crossGeometry ? crossRenderVS.get() : renderVS.get(), nullptr, 0);
			// Slot 0 is the particle buffer. The unsorted variant lifts SV_InstanceID
			// into the pool with the emitter's slotBase instead, which it reads out of
			// the emitter block.
			ID3D11ShaderResourceView* particleViews[] = { particleBuffer->srv.get(), nullptr };
			context->VSSetShaderResources(0, 2, particleViews);

			// The constant buffers this draw reads are bound once for the whole
			// pass, above the two draw loops: b0 is the per emitter block (this
			// emitter's, republished just above) and b1 is the per frame block.

			// StartInstanceLocation is 0 on purpose: it does not offset SV_InstanceID, so
			// RenderVS.hlsl adds this emitter's slotBase itself. Culling is disabled, so the
			// full slot range is drawn; the indirect call is kept, commented, for the culled
			// path.
//			if (cullParticles)
//				context->DrawInstancedIndirect(indirectArgsBuffer->resource.get(), 0);
//			else
//				context->DrawInstanced(4, quota, 0, 0);
			uint32_t instances = quota;
			if (crossGeometry && !BindCrossDraw(quota, definition.cross.planeCount, instances)) continue;
			if (spriteDepthDecision.drawSprites) context->DrawInstanced(4, instances, 0, 0);
		}
		if (ribbonDrawReady && spriteDepthDecision.drawSprites) {
			for (const auto& p : dynamicRenderParticipants) {
				if (p.renderMode != static_cast<uint32_t>(RenderMode::Ribbon) || p.ribbonDense >= ribbonRuntime.flows.size() || p.presetEmitterIndex >= emitters.size())
					continue;
				const auto& definition = emitters[p.presetEmitterIndex];
				if (definition.blendMode != BlendMode::Additive)
					continue;
				const auto& data = ribbonRuntime.flows[p.ribbonDense].data;
				uint32_t instances = 0;
				if (!BindRibbonDraw(data.ranges.y * data.render.z, 1u, p.ribbonDense, instances))
					continue;
				ID3D11ShaderResourceView* mainParticleView = particleBuffer ? particleBuffer->srv.get() : nullptr;
				context->VSSetShaderResources(0, 1, &mainParticleView);
				context->OMSetBlendState(additiveDrawBlend, nullptr, 0xFFFFFFFF);
				context->OMSetDepthStencilState(p.occlude && mainDSV ? occludeDepthStates[depthFuncIndex].get() : noDepthState, 0);
				context->VSSetShader(ribbonConsumer.vertex.get(), nullptr, 0);
				context->PSSetShader(ribbonConsumer.pixel[clipProbeActive].get(), nullptr, 0);
				EmitterData ed = BuildEmitterData(definition, definition.previousWorldPosition, p.globalInstanceId, p.slotBase, 0);
				ed.maxParticles = data.ranges.y * definition.ribbon.subdivisions;
				emitterCB->Update(ed);
				ID3D11Buffer* constants = emitterCB->CB();
				context->VSSetConstantBuffers(0, 1, &constants);
				context->PSSetConstantBuffers(0, 1, &constants);
				context->DrawInstanced(4, instances, 0, 0);
			}
		}
		if (!sortReady && spriteDepthDecision.drawSprites) {
			context->OMSetBlendState(transparentDrawBlend, nullptr, 0xFFFFFFFF);
			context->PSSetShader(clipProbeActive ? renderPSProbe.get() : renderPS.get(), nullptr, 0);
			context->OMSetDepthStencilState(settings.DepthOcclusion && mainDSV ? occludeDepthStates[depthFuncIndex].get() : noDepthState, 0);
			DrawDynamicUnsortedFallback(context);
		}

		// Then the alpha groups, one sorted draw per effective depth state. Additive
		// still goes first: it is a different OM blend operation, not part of the sort.
		for (size_t groupIndex = 0; sortReady && groupIndex < renderGroups.size(); ++groupIndex) {
			auto& group = renderGroups[groupIndex];

			// The same premultiplied material goes to this different OM blend state.
			context->OMSetBlendState(transparentDrawBlend, nullptr, 0xFFFFFFFF);
			context->PSSetShader(group.hasRibbon ? ribbonConsumer.pixel[clipProbeActive].get() : (clipProbeActive ? renderPSProbe.get() : renderPS.get()), nullptr, 0);

			// Occlusion is the group's: every emitter of it agrees on it.
			context->OMSetDepthStencilState(group.occlude && mainDSV ? occludeDepthStates[depthFuncIndex].get() : noDepthState, 0);

			// Sort the group's particles back to front, as one list.
			profiler->BeginPass("GPUParticles::Sort");
			bool meshSortReady = true;
			try { SortRenderGroup(group); }
			catch (...) { if(!group.hasMesh){profiler->EndPass();throw;} meshSortReady=false; }
			profiler->EndPass();
			bool meshFallback = false;
			if (group.hasMesh) {
				if (!spriteDepthDecision.drawSprites || (meshSortReady && DrawMeshGroup(group, true, lightingFrame))) continue;
				meshFallback = true;
				{
					static uint32_t lastMeshFallbackWarnFrame = UINT32_MAX;
					const uint32_t curFrame = globals::state ? globals::state->frameCount : 0u;
					if (lastMeshFallbackWarnFrame == UINT32_MAX || curFrame - lastMeshFallbackWarnFrame >= 300u) {
						lastMeshFallbackWarnFrame = curFrame;
						logger::warn("[GPU Particles] DrawMeshGroup fallback: meshSortReady={} entries={}/{} tris={}/{}",
							meshSortReady, group.totalEntries, meshRuntime ? meshRuntime->bridgeEntries : 0u,
							group.meshTriangles, meshRuntime ? meshRuntime->bridgeTriangles : 0u);
					}
				}
				// Optional Mesh preparation failed before drawing. Re-sort only the intact legacy population.
				std::erase_if(group.emitters, [&](uint32_t index) { return emitters[index].renderMode == RenderMode::Mesh; });
				group.totalEntries = 0; group.hasMesh = false; group.hasCross = false; group.hasRibbon = false; group.planeBudget = 1; group.effectivePlanes = 0;
				for (auto index : group.emitters) {
					auto& e = emitters[index]; const bool ribbon = e.renderMode == RenderMode::Ribbon;
					const uint32_t entries = EmitterSortEntryCount(e);
					e.groupEntryBase = group.totalEntries; group.totalEntries += entries;
					group.hasCross |= e.renderMode == RenderMode::CrossBillboard; group.hasRibbon |= ribbon;
					group.planeBudget = 1u; group.effectivePlanes += entries;
				}
				if (!group.totalEntries) continue;
				SortRenderGroup(group);
			}

			// The grouped draw. Slot 0 is the particle buffer, slot 1 the group's
			// sorted list, slot 2 the per emitter render data. The list holds the
			// group's pool slots, so the vertex shader does not have to lift
			// SV_InstanceID into the pool the way the per emitter draw does.
			//
			// The constant buffers are already bound - once for the whole pass,
			// above the additive loop - and this path must not depend on the
			// additive loop having run: an all-alpha configuration never enters
			// that loop's body, and the group would then draw with the engine's
			// leftovers instead of our own camera matrices.
			//
			// This draw reads the per frame block (b1: the camera matrices and the
			// flags) but not the per emitter block (b0): the sorted vertex shader
			// variant takes the emitter's curves, its origin and its index out of
			// the render data buffer instead, so fxc strips the emitter block
			// from that variant entirely. The block is still bound, so the draw
			// does not depend on that stripping.
			context->VSSetShader(group.hasRibbon ? (group.hasCross?ribbonConsumer.crossVertex.get():ribbonConsumer.sortedVertex.get()) : (group.hasCross ? crossRenderVSSorted.get() : renderVSSorted.get()), nullptr, 0);
			ID3D11ShaderResourceView* sortedViews[] = { particleBuffer ? particleBuffer->srv.get() : nullptr, sortSortedSlotBuffer->srv.get(), emitterRenderDataBuffer->srv.get() };
			context->VSSetShaderResources(0, 3, sortedViews);

			ribbonSlots->RestoreRasterizer();
			uint32_t instances = group.totalEntries;
			if (meshFallback && (group.hasCross || group.hasRibbon) && !BindMeshLegacyGeometry(group, instances)) continue;
			if(!meshFallback && group.hasRibbon && !BindRibbonDraw(group.totalEntries,group.planeBudget,UINT32_MAX,instances))continue;
			if (group.hasCross) {
				if (!crossDrawReady || (!meshFallback && !group.hasRibbon && !BindCrossDraw(group.totalEntries, group.planeBudget, instances))) continue;
				if ((updateTiming.frameIndex % 300u) == 0u)
					logger::info("[GPU Particles] Cross group {}: entries={} actualPlaneBudget={} submittedPlanes={} effectivePlanes={} emptyPlanes={} vertexRequests={}",
						groupIndex, group.totalEntries, group.planeBudget, instances, group.effectivePlanes,
						uint64_t(instances) - group.effectivePlanes, uint64_t(instances) * 4u);
			}
			if (spriteDepthDecision.drawSprites) context->DrawInstanced(4, instances, 0, 0);
		}

		ID3D11RenderTargetView* nullRenderTargets[] = { nullptr };
		context->OMSetRenderTargets(1, nullRenderTargets, nullptr);

		// Unbind the clip probe UAVs before reading them back: a resource cannot be copied while it is
		// still bound as an output, and D3D11ScopedPostFxBackup does not cover output merger UAVs.
		if (clipProbeActive && clipProbeBuffer && clipProbeBuffer->uav && clipProbeFlagBuffer && clipProbeFlagBuffer->uav) {
			ID3D11UnorderedAccessView* nullProbeViews[] = { nullptr, nullptr };
			context->OMSetRenderTargetsAndUnorderedAccessViews(D3D11_KEEP_RENDER_TARGETS_AND_DEPTH_STENCIL, nullptr, nullptr, 1, 2, nullProbeViews, nullptr);
		}

		// Independent static-volume pass AFTER sprites. Volume/volume overlap is
		// jointly integrated; sprite/volume transparent interleaving is not solved.
		volumeVisibilityAttempt.cameraGate = GPUParticlesVolume::VolumeCameraGate(volumeVisibilityTests, cameraResolvedThisFrame, volumeCameraMirrorValid,
			haveViewport && drawGate.HasViewport() && globals::state && drawGate.CapturedFrame() == globals::state->frameCount && drawGate.Viewport().IsUsable() &&
			viewport.MaxDepth > viewport.MinDepth && emitterRenderDataBuffer);
		if (lightProxyDebugMode == 0u && volumeVisibilityAttempt.cameraGate) {
			std::vector<GPUParticlesVolume::Renderer::Request> volumeRequests;
			for (uint32_t index = 0; index < emitters.size(); ++index) {
				const auto& definition = emitters[index];
				if (definition.volume && definition.quota > 0)
					volumeRequests.push_back({
						definition.volumeAsset, index, definition.slotBase, definition.quota,
						GPUParticlesVolume::VolumeOcclusion(volumeVisibilityTests, EmitterOccluded(definition)),
						definition.volumeShading.shadowStrength,
						definition.volumeShading.scatteringG,
						definition.volumeShading.ambientOcclusion,
						definition.volumeShading.maxSteps,
						definition.volumeShading.multiScatter,
						definition.sceneLight.receiveParticleLights,
						definition.sceneLight.receiveLightMask
					});
			}
			for (const auto& participant : dynamicRenderParticipants) {
				if (participant.quota == 0 || participant.slotBase == UINT32_MAX || participant.presetEmitterIndex >= emitters.size())
					continue;
				const auto& definition = emitters[participant.presetEmitterIndex];
				if (definition.volume)
					volumeRequests.push_back({
						definition.volumeAsset, participant.globalInstanceId, participant.slotBase, participant.quota,
						GPUParticlesVolume::VolumeOcclusion(volumeVisibilityTests, participant.occlude),
						definition.volumeShading.shadowStrength,
						definition.volumeShading.scatteringG,
						definition.volumeShading.ambientOcclusion,
						definition.volumeShading.maxSteps,
						definition.volumeShading.multiScatter,
						participant.receiveParticleLights,
						participant.receiveLightMask
					});
			}
			if (!volumeRequests.empty()) {
				if (!volumeRenderer.compilationAttempted) {
					volumeRenderer.compilationAttempted = true;
					try {
						std::vector<std::pair<const char*, const char*>> defines{ { "GPUPARTICLES_SCENE_VOLUMETRIC_FOG", "1" } };
						if (globals::features::exponentialHeightFog.loaded) defines.push_back({ "EXP_HEIGHT_FOG", nullptr });
						if (settings.TransparentMotionVectors) defines.emplace_back("GPUPARTICLES_TRANSPARENT_MOTION", "1");
						if (globals::features::ibl.loaded) defines.push_back({ "IBL", nullptr });
						if (globals::features::screenSpaceGI.loaded) defines.push_back({ "SSGI", nullptr });
						if (globals::features::volumetricShadows.loaded) defines.push_back({ "VOLUMETRIC_SHADOWS", nullptr });
						if (globals::features::skylighting.loaded && globals::features::skylighting.texProbeArray) defines.push_back({ "SKYLIGHTING", nullptr });
						if (globals::features::lightLimitFix.loaded) defines.push_back({ "LIGHT_LIMIT_FIX", "1" });
						if (globals::features::inverseSquareLighting.loaded) defines.push_back({ "ISL", "1" });
						volumeRenderer.vertexShader.Attach(static_cast<ID3D11VertexShader*>(Util::CompileShader(L"Data\\Shaders\\GPUParticles\\VolumeBoxVS.hlsl", {}, "vs_5_0")));
						volumeRenderer.pixelShader.Attach(static_cast<ID3D11PixelShader*>(Util::CompileShader(L"Data\\Shaders\\GPUParticles\\VolumePS.hlsl", defines, "ps_5_0")));
						volumeRenderer.froxelInjectCS.Attach(static_cast<ID3D11ComputeShader*>(Util::CompileShader(L"Data\\Shaders\\GPUParticles\\VolumeFroxelInjectCS.hlsl", defines, "cs_5_0")));
						volumeRenderer.froxelLightCS.Attach(static_cast<ID3D11ComputeShader*>(Util::CompileShader(L"Data\\Shaders\\GPUParticles\\VolumeFroxelLightCS.hlsl", defines, "cs_5_0")));
						volumeRenderer.froxelIntegrateCS.Attach(static_cast<ID3D11ComputeShader*>(Util::CompileShader(L"Data\\Shaders\\GPUParticles\\VolumeFroxelIntegrateCS.hlsl", defines, "cs_5_0")));
						volumeRenderer.froxelApplyVS.Attach(static_cast<ID3D11VertexShader*>(Util::CompileShader(L"Data\\Shaders\\GPUParticles\\VolumeVS.hlsl", {}, "vs_5_0")));
						volumeRenderer.froxelApplyPS.Attach(static_cast<ID3D11PixelShader*>(Util::CompileShader(L"Data\\Shaders\\GPUParticles\\VolumeFroxelApplyPS.hlsl", defines, "ps_5_0")));
						if (!volumeRenderer.vertexShader || !volumeRenderer.pixelShader)
							logger::warn("[GPU Particles] Volume shader compilation failed; only volume rendering disabled until shader cache clear");
						else if (!volumeRenderer.froxelInjectCS || !volumeRenderer.froxelLightCS || !volumeRenderer.froxelIntegrateCS || !volumeRenderer.froxelApplyVS || !volumeRenderer.froxelApplyPS)
							logger::warn("[GPU Particles] Volume Froxel shader compilation failed; falling back to OBB raymarch");
					} catch (const std::exception& error) {
						logger::warn("[GPU Particles] Volume shader compilation failed: {}; sprites unaffected", error.what());
					}
				}
				volumeRenderer.LoadAssets(globals::d3d::device, volumeRequests);
				volumeVisibilityAttempt.inverseFinite = false;
				GPUParticlesVolume::Frame frame;
				DirectX::XMFLOAT4X4 view, projection, viewProjection;
				std::memcpy(&view, &perFrame.cameraView, sizeof(view));
				std::memcpy(&projection, &perFrame.cameraProj, sizeof(projection));
				std::memcpy(&viewProjection, &perFrame.cameraViewProj, sizeof(viewProjection));
				// ToMatrix copies the engine rows verbatim. RenderVS declares row_major
				// matrices and uses column vectors: clip = P * V * relativeWorld, or
				// clip = VP * relativeWorld for the terrain selector. VolumePS uses a
				// ROW vector for unprojection, so its matrix is transpose(inverse(F)).
				const bool terrainViewProjection = (perFrame.padding0 & kPerFrameFlagTerrainViewProj) != 0;
				const auto forward = terrainViewProjection ? DirectX::XMLoadFloat4x4(&viewProjection) :
					DirectX::XMLoadFloat4x4(&projection) * DirectX::XMLoadFloat4x4(&view);
				DirectX::XMVECTOR determinant;
				const auto inverse = DirectX::XMMatrixTranspose(DirectX::XMMatrixInverse(&determinant, forward));
				DirectX::XMStoreFloat4x4(&frame.inverseClip, inverse);
				DirectX::XMFLOAT4X4 forwardMatrix{};
				DirectX::XMStoreFloat4x4(&forwardMatrix, forward);
				const float determinantValue = DirectX::XMVectorGetX(determinant);
				bool finite = std::isfinite(determinantValue) && determinantValue != 0;
				const float* values = &frame.inverseClip._11;
				for (uint32_t i = 0; i < 16; ++i) finite = finite && std::isfinite(values[i]);
				if (finite) {
					volumeVisibilityAttempt.inverseFinite = true;
					const auto eye = Util::GetEyePosition();
					frame.eye = { eye.x, eye.y, eye.z, 0 };
					frame.viewport = { viewport.TopLeftX, viewport.TopLeftY, viewport.Width, viewport.Height };
					frame.depthRange = { viewport.MinDepth, viewport.MaxDepth, 0, 0 };
					frame.control.z = settings.UseTextureColor ? 1u : 0u;
					frame.control.w = globals::state ? globals::state->frameCount : 0u;
					if (settings.TransparentMotionVectors) {
						auto* volumeMotionFrame = perFrameCB->CB();
						context->PSSetConstantBuffers(1, 1, &volumeMotionFrame);
					}
					GPUParticlesVolume::Renderer::PointLightInputs volumePointInputs{};
					if (lightingFrame.point.available && globals::features::lightLimitFix.loaded) {
						auto& llf = globals::features::lightLimitFix;
						const uint32_t frameNum = globals::state ? globals::state->frameCount : 0u;
						const bool particleLightsValid = sceneLightInject.valid &&
							sceneLightInject.lastFrame == frameNum &&
							sceneLightInject.lastCpuBase == llf.particleSnapshot.clusteredCount &&
							sceneLightInject.owners != nullptr;
						volumePointInputs.constants = pointLighting.constants ? pointLighting.constants->CB() : nullptr;
						volumePointInputs.lights = llf.lights ? llf.lights->srv.get() : nullptr;
						volumePointInputs.list = llf.lightIndexList ? llf.lightIndexList->srv.get() : nullptr;
						volumePointInputs.grid = llf.lightGrid ? llf.lightGrid->srv.get() : nullptr;
						volumePointInputs.shadows = pointLighting.shadows ? pointLighting.shadows->srv.get() : nullptr;
						volumePointInputs.rooms = pointLighting.rooms ? pointLighting.rooms->srv.get() : nullptr;
						volumePointInputs.shadowMap = pointLighting.activeShadowMap;
						volumePointInputs.extraLights = pointLighting.extraLights ? pointLighting.extraLights->srv.get() : nullptr;
						volumePointInputs.totalCount = llf.lightTotalCount ? llf.lightTotalCount->srv.get() : nullptr;
						volumePointInputs.owners = particleLightsValid ? sceneLightInject.owners->srv.get() : nullptr;
					}
					GPUParticlesVolume::Renderer::BounceInputs volumeBounceInputs{};
					if (settings.EnableScreenSpaceBounce && haveViewport && viewport.TopLeftX == 0 && viewport.TopLeftY == 0 && globals::state) {
						if (const auto* ssgiInputs = globals::features::screenSpaceGI.GetDiffuseGatherInputs(globals::state->frameCount)) {
							const uint32_t bounceMode = std::min(ssgiInputs->resolutionMode, 2u);
							if (!volumeRenderer.froxelBounceCS[bounceMode] && !volumeRenderer.froxelBounceAttempted[bounceMode]) {
								volumeRenderer.froxelBounceAttempted[bounceMode] = true;
								std::vector<std::pair<const char*, const char*>> bDefines{ { "GI", "1" }, { "GPUPARTICLES_BOUNCE_FROXEL", "1" } };
								if (bounceMode == 1u) bDefines.emplace_back("HALF_RES", "1");
								if (bounceMode == 2u) bDefines.emplace_back("QUARTER_RES", "1");
								volumeRenderer.froxelBounceCS[bounceMode].Attach(static_cast<ID3D11ComputeShader*>(Util::CompileShader(
									L"Data\\Shaders\\GPUParticles\\ParticleScreenSpaceBounceCS.hlsl", bDefines, "cs_5_0", "GatherParticleScreenSpaceBounce")));
							}
							volumeBounceInputs = {
								ssgiInputs->constants, ssgiInputs->camera, ssgiInputs->workingDepth,
								ssgiInputs->radiance, ssgiInputs->noise, ssgiInputs->normals,
								ssgiInputs->pointClamp, ssgiInputs->linearClamp, ssgiInputs->frame, bounceMode,
								settings.EnableScreenSpaceBounce && settings.DebugVisualizeBounce
							};
						}
					}
					profiler->BeginPass("GPUParticles::Volume");
					volumeRenderer.Draw(globals::d3d::device, context, volumeRequests, frame, forwardMatrix, main.RTV,
						Util::GetCurrentSceneDepthSRV(true), particleBuffer->srv.get(),
						emitterRenderDataBuffer->srv.get(), pointResult,
						emitterTextureArray ? emitterTextureArray->srv.get() : nullptr, linearClampSampler.get(), motionTarget, &sceneMotionBlends, volumePointInputs, volumeBounceInputs);
					volumeVisibilityAttempt.result = volumeRenderer.lastDrawResult;
					profiler->EndPass();
				}
			}
		}

		// What the vertex shader computed, straight out of the pixel stage (see kClipProbeWords). The
		// payload is the view space position and positionCS.w of ONE fragment - the four floats were
		// published by a single 128 bit atomic exchange, so they cannot be mixed - and the flag says
		// whether any fragment ran at all. The pointers are named because a missing line has to be
		// distinguishable from a line reporting zeroes.
		//
		// The read back only runs on the frames the probe variant was bound: without it the buffer
		// still holds the last probe's values, and copying them back would report a stale frame.
		if (clipProbeActive && (!clipProbeStaging || !clipProbeBuffer || !clipProbeBuffer->uav || !clipProbeFlagStaging || !clipProbeFlagBuffer || !clipProbeFlagBuffer->uav)) {
			logger::warn("[GPU Particles] DIAGV clipProbe unavailable staging={} buffer={} uav={} flagStaging={} flagBuffer={} flagUav={}",
				static_cast<const void*>(clipProbeStaging ? clipProbeStaging->resource.get() : nullptr),
				static_cast<const void*>(clipProbeBuffer ? clipProbeBuffer->resource.get() : nullptr),
				static_cast<const void*>(clipProbeBuffer ? clipProbeBuffer->uav.get() : nullptr),
				static_cast<const void*>(clipProbeFlagStaging ? clipProbeFlagStaging->resource.get() : nullptr),
				static_cast<const void*>(clipProbeFlagBuffer ? clipProbeFlagBuffer->resource.get() : nullptr),
				static_cast<const void*>(clipProbeFlagBuffer ? clipProbeFlagBuffer->uav.get() : nullptr));
		} else if (clipProbeActive) {
			context->CopyResource(clipProbeStaging->resource.get(), clipProbeBuffer->resource.get());
			context->CopyResource(clipProbeFlagStaging->resource.get(), clipProbeFlagBuffer->resource.get());

			float payload[kClipProbeWords] = { 0.0f, 0.0f, 0.0f, 0.0f };
			bool havePayload = false;
			D3D11_MAPPED_SUBRESOURCE clipMapped{};
			if (SUCCEEDED(context->Map(clipProbeStaging->resource.get(), 0, D3D11_MAP_READ, 0, &clipMapped))) {
				std::memcpy(payload, clipMapped.pData, sizeof(payload));
				context->Unmap(clipProbeStaging->resource.get(), 0);
				havePayload = true;
			}

			uint32_t flag = 0;
			D3D11_MAPPED_SUBRESOURCE flagMapped{};
			if (SUCCEEDED(context->Map(clipProbeFlagStaging->resource.get(), 0, D3D11_MAP_READ, 0, &flagMapped))) {
				flag = *static_cast<const uint32_t*>(flagMapped.pData);
				context->Unmap(clipProbeFlagStaging->resource.get(), 0);
			}

			// The probe carries the quad centre NDC in x,y now (RenderVS/RenderPS), so this is
			// directly comparable with the CPU projection the overlay draws.
			lastProbeNdc = float2(payload[0], payload[1]);
			lastProbeValid = (flag != 0u);
			logger::info("[GPU Particles] DIAGV gpuCentreNdc=({:.4f},{:.4f}) pixel=({:.1f},{:.1f}) wrote={} z={:.3f} clipW={:.3f}",
				payload[0], payload[1],
				(payload[0] * 0.5 + 0.5) * 2560.0, (0.5 - payload[1] * 0.5) * 1440.0,
				flag != 0u, payload[2], payload[3]);
			(void)havePayload;
		}

		// The anchor follows its node. The position is refreshed HERE, before the
		// probe uploads it, so the measurement is taken at the node's current
		// place and not at the one it had when the anchor was bound.
		UpdateShadowAnchorFollow();

		// The fixed world anchor probe. It runs HERE, at the end of the particle
		// pass, for two reasons: the four resources it reads - the shared data
		// block, the engine's per frame block, the shadow map and the
		// directional shadow data - are the ones the particle pass has bound, and
		// they are the very same four the production shadow path reads; and the
		// probe is a pass of its own, so the particle draw never binds a UAV and
		// keeps its early-Z rejection.
		//
		// It is LOW FREQUENCY on purpose: the probe measures one point, and the
		// point does not move, so a few measurements a second are plenty. A probe
		// that ran every frame would cost a copy and a read back every frame for
		// numbers that change only when the camera turns.
		if (shadowAnchorDiagnostics.enabled && shadowAnchorDiagnostics.captured && !anchorProbeFailed &&
			!anchorProbePending && (frameIndex % kAnchorProbeInterval) == 0) {
			RunShadowAnchorProbe();
		}
		// The read back is separate from the run, and it never waits: a copy that
		// has not reached the GPU yet is skipped and read on a later frame.
		if (shadowAnchorDiagnostics.enabled && shadowAnchorDiagnostics.captured && !anchorProbeFailed &&
			anchorProbePending && frameIndex != anchorProbeFrame)
			ReadBackShadowAnchor();

		// TEMP DIAGNOSTIC (docs/particle-emission-pool.md section 17, probe I5): compare the grid captured before
		// the draw with the one captured now. The difference is the particles alone, so
		// the peak cell and the ASCII map below show exactly where the cluster landed.
		if (measureFrame) {
			diagReadGrid(diagAfter);

			float diagMaxDiff = 0.0f;
			uint32_t diagPeakGX = 0;
			uint32_t diagPeakGY = 0;
			for (uint32_t diagGY = 0; diagGY < kDiagGH; ++diagGY) {
				for (uint32_t diagGX = 0; diagGX < kDiagGW; ++diagGX) {
					const float diagDiff = diagAfter[diagGY][diagGX] - diagBefore[diagGY][diagGX];
					if (diagDiff > diagMaxDiff) {
						diagMaxDiff = diagDiff;
						diagPeakGX = diagGX;
						diagPeakGY = diagGY;
					}
				}
			}

			D3D11_TEXTURE2D_DESC diagTexDesc{};
			main.texture->GetDesc(&diagTexDesc);
			logger::info(
				"[GPU Particles] DIAGR peak=({:.3f},{:.3f}) cell=({},{}) mag={:.0f} fmt={} msaa={} tex={}x{}",
				(static_cast<float>(diagPeakGX) + 0.5f) / static_cast<float>(kDiagGW),
				(static_cast<float>(diagPeakGY) + 0.5f) / static_cast<float>(kDiagGH),
				diagPeakGX, diagPeakGY, diagMaxDiff,
				static_cast<uint32_t>(diagTexDesc.Format), diagTexDesc.SampleDesc.Count,
				diagTexDesc.Width, diagTexDesc.Height);

			const char* diagRamp = " .:-=+*#%@";
			for (uint32_t diagGY = 0; diagGY < kDiagGH; ++diagGY) {
				char diagLine[kDiagGW + 1];
				for (uint32_t diagGX = 0; diagGX < kDiagGW; ++diagGX) {
					const float diagDiff = diagAfter[diagGY][diagGX] - diagBefore[diagGY][diagGX];
					int diagLevel = diagMaxDiff > 0.0f ? static_cast<int>(diagDiff / diagMaxDiff * 9.0f + 0.5f) : 0;
					diagLevel = std::clamp(diagLevel, 0, 9);
					diagLine[diagGX] = diagRamp[diagLevel];
				}
				diagLine[kDiagGW] = '\0';
				logger::info("[GPU Particles] DIAGR row={:02} |{}|", diagGY, diagLine);
			}
		}

		// Binding a depth stencil view unbinds any shader resource view of the same
		// texture (D3D11 does not let a texture be read and written at once), so
		// the scene depth SRV the deferred chain published at t17 may have been
		// dropped by the draw. It does not have to be put back by hand: the state
		// guard restores the slot to the value it had on entry, which is that same
		// view. Forcing a new binding there instead would replace the engine's
		// own view with whatever the helper reports at that moment
		// (docs/issues/deferred-state-backup.md).

		profiler->EndPass();

		if (settings.DebugVisualizeMotionVectors && main.RTV && engineMotion.SRV) {
			if (motionTarget) {
				ID3D11RenderTargetView* mainOnly[] = { main.RTV };
				context->OMSetRenderTargets(1, mainOnly, nullptr);
			}
			motionReadAliases.reset();
			if (!motionVectorDebugAttempted) {
				motionVectorDebugAttempted = true;
				try {
					motionVectorDebugVS.attach(static_cast<ID3D11VertexShader*>(Util::CompileShader(L"Data\\Shaders\\GPUParticles\\VolumeVS.hlsl", {}, "vs_5_0")));
					motionVectorDebugPS.attach(static_cast<ID3D11PixelShader*>(Util::CompileShader(L"Data\\Shaders\\GPUParticles\\MotionVectorDebugPS.hlsl", {}, "ps_5_0")));
				} catch (const std::exception& error) {
					logger::warn("[GPU Particles] MotionVectorDebug shader compilation failed: {}", error.what());
				}
			}
			if (motionVectorDebugVS && motionVectorDebugPS) {
				if (!motionVectorDebugBlend) {
					D3D11_BLEND_DESC bd{};
					auto& rt = bd.RenderTarget[0];
					rt.BlendEnable = TRUE;
					rt.SrcBlend = D3D11_BLEND_SRC_ALPHA;
					rt.DestBlend = D3D11_BLEND_INV_SRC_ALPHA;
					rt.BlendOp = D3D11_BLEND_OP_ADD;
					rt.SrcBlendAlpha = D3D11_BLEND_ZERO;
					rt.DestBlendAlpha = D3D11_BLEND_ONE;
					rt.BlendOpAlpha = D3D11_BLEND_OP_ADD;
					rt.RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
					globals::d3d::device->CreateBlendState(&bd, motionVectorDebugBlend.put());
					Util::SetResourceName(motionVectorDebugBlend.get(), "GPUParticles::MotionDebugBlend");
				}
				if (!motionVectorDebugRaster) {
					D3D11_RASTERIZER_DESC rd{};
					rd.FillMode = D3D11_FILL_SOLID;
					rd.CullMode = D3D11_CULL_NONE;
					rd.DepthClipEnable = FALSE;
					globals::d3d::device->CreateRasterizerState(&rd, motionVectorDebugRaster.put());
					Util::SetResourceName(motionVectorDebugRaster.get(), "GPUParticles::MotionDebugRaster");
				}
				if (!motionVectorDebugDepth) {
					D3D11_DEPTH_STENCIL_DESC dd{};
					dd.DepthEnable = FALSE;
					dd.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO;
					dd.DepthFunc = D3D11_COMPARISON_ALWAYS;
					globals::d3d::device->CreateDepthStencilState(&dd, motionVectorDebugDepth.put());
					Util::SetResourceName(motionVectorDebugDepth.get(), "GPUParticles::MotionDebugDepth");
				}
				GPUParticlesVolume::Bindings debugBackup(context);
				ID3D11RenderTargetView* mainOnly[] = { main.RTV };
				context->OMSetRenderTargets(1, mainOnly, nullptr);
				ID3D11ShaderResourceView* mvSrv = engineMotion.SRV;
				context->PSSetShaderResources(0, 1, &mvSrv);
				context->OMSetBlendState(motionVectorDebugBlend.get(), nullptr, ~0u);
				context->OMSetDepthStencilState(motionVectorDebugDepth.get(), 0);
				context->RSSetState(motionVectorDebugRaster.get());
				context->IASetInputLayout(nullptr);
				context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
				context->GSSetShader(nullptr, nullptr, 0);
				context->HSSetShader(nullptr, nullptr, 0);
				context->DSSetShader(nullptr, nullptr, 0);
				context->VSSetShader(motionVectorDebugVS.get(), nullptr, 0);
				context->PSSetShader(motionVectorDebugPS.get(), nullptr, 0);
				context->Draw(3, 0);
			}
		}
	}

	// The whole exit sequence: the particle's own bindings go first, then the
	// engine's bindings go back - the shared backup's render targets, the slots it
	// covers and the ones it does not.
	ribbonSlots.reset();
	ribbonDrawAliases.reset();
	crossSlots.Restore();
	particleSlots.RestoreAll();
}

#undef I18N_KEY_PREFIX