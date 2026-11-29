#pragma once

#include "Buffer.h"

struct ExponentialHeightFog : Feature
{
private:
	static constexpr std::string_view MOD_ID = "180146";

public:
	virtual inline std::string GetName() override { return "Exponential Height Fog"; }
	virtual std::string GetDisplayName() override { return T("feature.exponential_height_fog.name", "Exponential Height Fog"); }
	virtual inline std::string GetShortName() override { return "ExponentialHeightFog"; }
	virtual inline std::string GetFeatureModLink() override { return MakeNexusModURL(MOD_ID); }
	virtual std::string_view GetCategory() const override { return FeatureCategories::kLighting; }

	virtual inline std::pair<std::string, std::vector<std::string>> GetFeatureSummary() override
	{
		return { T("feature.exponential_height_fog.description", "Exponential Height Fog adds a realistic fog effect that increases in density with height, enhancing atmospheric depth and immersion in the game environment."),
			{ T("feature.exponential_height_fog.key_feature_1", "Added exponential height fog effect"),
				T("feature.exponential_height_fog.key_feature_2", "Adapted to vanilla fog settings"),
				T("feature.exponential_height_fog.key_feature_3", "Creates atmospheric depth") } };
	};

	virtual inline std::string_view GetShaderDefineName() override { return "EXP_HEIGHT_FOG"; }
	bool HasShaderDefine(RE::BSShader::Type) override { return true; };

	/** @brief Draws the ImGui settings UI for fog parameters and volumetric fog options. */
	virtual void DrawSettings() override;
	/** @brief Creates samplers and the volumetric fog constant buffer. */
	virtual void SetupResources() override;
	/** @brief Releases all cached volumetric fog compute shaders so they can be recompiled. */
	virtual void ClearShaderCache() override;
	/**
	 * @brief Runs the volumetric fog pipeline: material setup, conservative depth,
	 * light scattering, and front-to-back integration.
	 */
	virtual void Prepass() override;
	/** @brief Recomputes a pending current-frame preview against final scene depth, then commits its history once. */
	void RefreshForFinalSceneDepth();
	/** @brief Commits a still-valid current-frame preview once when deferred scene depth was not merged. */
	void CommitPendingSceneDepthHistory() noexcept;
	/** @brief Binds same-frame t19 (or null) for an immediate main-view draw. Caller scopes/restores t19. */
	void BindIntegratedLightScatteringForMainView(ID3D11DeviceContext* context, ID3D11Buffer* frameBuffer, const float3& eye) noexcept;

	virtual void RestoreDefaultSettings() override;
	virtual void LoadSettings(json& o_json) override;
	virtual void SaveSettings(json& o_json) override;

	/** @brief Registers all fog parameters as weather-interpolatable variables. */
	void RegisterWeatherVariables() override;
	/** @brief Captures the current directional shadow map SRV for use in volumetric fog light scattering. */
	void CaptureDirectionalShadowMap();

	struct alignas(16) Settings
	{
		uint enabled = 0;
		uint useDynamicCubemaps = 1;
		float startDistance = 0.0f;
		float fogHeight = 0.0f;
		float fogHeightFalloff = 0.2f;
		float fogDensity = 0.005f;
		float directionalInscatteringMultiplier = 1.0f;
		float directionalInscatteringAnisotropy = 0.2f;
		float4 inscatteringTint = { 1.0f, 1.0f, 1.0f, 1.0f };
		float cubemapMipLevel = 8.0f;
		float sunlightAttenuationAmount = 1.0f;
		uint respectVanillaFogFade = 0;
		uint disableVanillaFog = 1;
		float4 fogInscatteringColor = { 0.0f, 0.0f, 0.0f, 1.0f };
		float originalFogColorAmount = 0.0f;
		uint volumetricFogEnabled = 0;
		uint volumetricGridPixelSize = 16;
		uint volumetricGridSizeZ = 64;
		float volumetricFogDistance = 60000.0f;
		float volumetricFogStartDistance = 0.0f;
		float volumetricFogNearFadeInDistance = 1000.0f;
		float volumetricFogExtinctionScale = 1.0f;
		float4 volumetricFogAlbedo = { 1.0f, 1.0f, 1.0f, 1.0f };
		float4 volumetricFogEmissive = { 0.0f, 0.0f, 0.0f, 0.0f };
		float volumetricDirectionalScatteringIntensity = 1.0f;
		float volumetricShadowBias = 0.002f;
		float volumetricDepthDistributionScale = 8.0f;
		float volumetricSkyLightingIntensity = 1.0f;
		float volumetricFogScatteringDistribution = 0.2f;
		float volumetricHistoryWeight = 0.96f;
		uint volumetricHistoryMissSampleCount = 4;
		float volumetricSampleJitterMultiplier = 0.0f;
		float volumetricUpsampleJitterMultiplier = 1.0f;
		float volumetricLocalLightScatteringIntensity = 1.0f;
		float2 pad0;
	} settings;
	STATIC_ASSERT_ALIGNAS_16(Settings);

	Settings GetCommonBufferData() const;

private:
	struct VolumetricFogCB
	{
		DirectX::XMUINT4 gridSizeAndFlags = {};
		float4 invGridSizeAndNearFade = {};
		float4 gridZParams = {};
		float4x4 clipToWorld = {};
		float4 frameJitterOffsets[16] = {};
		float4 historyParameters = {};
		float4 jitterParameters = {};  // x = LightScatteringSampleJitterMultiplier, y = StateFrameIndexMod8, zw = unused
	};
	STATIC_ASSERT_ALIGNAS_16(VolumetricFogCB);

	void ComputeVolumetricFog(bool commitHistory);
	void ResetVolumetricHistory() noexcept;
	bool HasCurrentPendingSceneDepthHistory() const noexcept;
	void CommitSceneDepthHistory() noexcept;
	void EnsureVolumetricResources();
	void ReleaseVolumetricResources();
	void BindIntegratedLightScattering();
	void InvalidateIntegratedLightScattering();
	ID3D11ComputeShader* GetMaterialSetupCS();
	ID3D11ComputeShader* GetConservativeDepthCS();
	ID3D11ComputeShader* GetLightScatteringCS();
	ID3D11ComputeShader* GetIntegrationCS();

	std::unique_ptr<Texture3D> vBufferA;
	std::unique_ptr<Texture2D> conservativeDepth;
	std::unique_ptr<Texture2D> conservativeDepthHistory;
	std::unique_ptr<Texture3D> lightScattering;
	std::unique_ptr<Texture3D> lightScatteringHistory;
	std::unique_ptr<Texture3D> integratedLightScattering;
	std::unique_ptr<ConstantBuffer> volumetricFogCB;
	winrt::com_ptr<ID3D11SamplerState> linearSampler;
	winrt::com_ptr<ID3D11SamplerState> shadowSampler;
	winrt::com_ptr<ID3D11ShaderResourceView> directionalShadowMap;
	bool volumetricShadersFailed = false;
	bool hasIntegratedLightScattering = false;
	uint32_t integratedLightScatteringFrame = 0;
	// The late main-view draw can re-use the engine buffer only while it still
	// describes the view used to build the froxels. Pointers are identity only.
	struct IntegratedLightScatteringView
	{
		float4x4 unjitteredViewProjection{};
		float3 eye{};
		ID3D11Buffer* frameBuffer = nullptr;
		ID3D11Device* device = nullptr;
		ID3D11DeviceContext* context = nullptr;
	} integratedLightScatteringView;
	ID3D11ComputeShader* materialSetupCS = nullptr;
	ID3D11ComputeShader* conservativeDepthCS = nullptr;
	ID3D11ComputeShader* lightScatteringCS = nullptr;
	ID3D11ComputeShader* integrationCS = nullptr;
	DirectX::XMUINT4 currentGridSize = {};
	// Stable scalar identity only: no Field, SRV, matrix, or COM crosses frames.
	struct SolarHistoryKey
	{
		uint64_t particle = 0, assets = 0, output = 0;
		bool requested = false, authorized = false, textureColor = false;
		bool operator==(const SolarHistoryKey&) const = default;
	} solarHistoryKey;
	SolarHistoryKey CaptureSolarHistoryKey() const;
	struct PendingSceneDepthHistory
	{
		SolarHistoryKey solarKey;
		uint64_t resourceGeneration = 0;
		// Same-frame identity tokens only; neither owns nor dereferences a device/context.
		uintptr_t deviceIdentity = 0, contextIdentity = 0;
		uint32_t frame = UINT32_MAX;
		bool temporalEnabled = false, depthPresent = false, valid = false;
	} pendingSceneDepthHistory;
	uint64_t volumetricResourceGeneration = 0;
	bool hasLightScatteringHistory = false;
	bool hasConservativeDepthHistory = false;
	uint32_t lastPrepassFrame = UINT32_MAX;
};
