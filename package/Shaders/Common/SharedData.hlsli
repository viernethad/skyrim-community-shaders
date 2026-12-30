#ifndef __SHARED_DATA_DEPENDENCY_HLSL__
#define __SHARED_DATA_DEPENDENCY_HLSL__

#include "Common/ReverseZ.hlsli"

#include "Common/FrameBuffer.hlsli"
#include "Common/NamespacedCBuffer.hlsli"
#include "Common/Spherical Harmonics/SphericalHarmonics.hlsli"
#include "Common/VR.hlsli"

namespace SharedData
{

#if defined(PSHADER) || defined(CSHADER) || defined(COMPUTESHADER)
	ORG_SHARED_CBUFFER(SharedData, SharedData, 5)
	{
		float4 NSCB(SharedData, WaterData)[25];
		float4 NSCB(SharedData, DirLightDirection);
		float4 NSCB(SharedData, DirLightColor);
		float4 NSCB(SharedData, CameraData);
		float4 NSCB(SharedData, BufferDim);
		float NSCB(SharedData, Timer);
		uint NSCB(SharedData, FrameCount);
		uint NSCB(SharedData, FrameCountAlwaysActive);
		ORG_SHARED_BOOL NSCB(SharedData, InInterior);                // If the area lacks a directional shadow light e.g. the sun or moon
		ORG_SHARED_BOOL NSCB(SharedData, InMapMenu);                 // If the world/local map is open (note that the renderer is still deferred here)
		ORG_SHARED_BOOL NSCB(SharedData, HideSky);                   // HideSky flag in WorldSpace, e.g. Blackreach
		float NSCB(SharedData, MipBias);                  // Offset to mip level for TAA sharpness
		float NSCB(SharedData, WaterSystemHeight);        // TES::GetWaterHeight at eye-0 in camera-relative Z; -FLT_MAX when no water body found
		float NSCB(SharedData, RefractionScale);          // Global scale for ImageSpace refraction heat warp (1.0 = base CSX)
		float NSCB(SharedData, PBRMetalReflectionScale);  // Global scale for PBR metal reflections (1.0 = default)
		float NSCB(SharedData, PBRMetalHighlightScale);   // Global scale for direct PBR metal highlights (1.0 = default)
		uint NSCB(SharedData, HasDirectionalShadows);     // Exterior or Interior Sun directional shadow availability
		float NSCB(SharedData, VolumetricLightingSaturation);
		float NSCB(SharedData, VolumetricLightingReserved);
		float NSCB(SharedData, SSSHumanMaleIntensity);
		float NSCB(SharedData, SSSHumanMaleSaturation);
		float NSCB(SharedData, SSSHumanMaleBrightness);
		float NSCB(SharedData, SSSHumanMaleBaseSaturation);
		float NSCB(SharedData, SSSHumanFemaleIntensity);
		float NSCB(SharedData, SSSHumanFemaleSaturation);
		float NSCB(SharedData, SSSHumanFemaleBrightness);
		float NSCB(SharedData, SSSHumanFemaleBaseSaturation);
		uint NSCB(SharedData, VolumetricShadowsEnabled);
		float NSCB(SharedData, VolumetricLightingOpacity);
		float4 NSCB(SharedData, AmbientSHR);
		float4 NSCB(SharedData, AmbientSHG);
		float4 NSCB(SharedData, AmbientSHB);
		float4 NSCB(SharedData, VRFoveationData0);          // x=center scale, y=feather, z=horizontal scale, w=lighting auxiliary mode: 0 off, 1 feathered, 2 hard cutoff
		float4 NSCB(SharedData, VRFoveationModes);          // x=SSR raymarch mode, y=water parallax mode, z=Wetterness dynamic detail mode, w=unused: 0 off, 1 feathered, 2 hard cutoff
		float4 NSCB(SharedData, VRFoveationCenterOffsets);  // xy=left eye offset, zw=right eye offset

		float4 NSCB(SharedData, VolumetricLightingCustomColor);  // rgb=custom color, w=contribution
		float4 NSCB(SharedData, VolumetricLightingClarity);      // x=haze suppression, y=shaft intensity, zw=reserved
	};
	ORG_SHARED_VIEW(SharedData)
	ORG_SHARED_ARRAY_ALIAS(SharedData, SharedData, float4, WaterData, 25)
	ORG_SHARED_ALIAS(SharedData, SharedData, float4, DirLightDirection)
	ORG_SHARED_ALIAS(SharedData, SharedData, float4, DirLightColor)
	ORG_SHARED_ALIAS(SharedData, SharedData, float4, CameraData)
	ORG_SHARED_ALIAS(SharedData, SharedData, float4, BufferDim)
	ORG_SHARED_ALIAS(SharedData, SharedData, float, Timer)
	ORG_SHARED_ALIAS(SharedData, SharedData, uint, FrameCount)
	ORG_SHARED_ALIAS(SharedData, SharedData, uint, FrameCountAlwaysActive)
	ORG_SHARED_ALIAS(SharedData, SharedData, bool, InInterior)
	ORG_SHARED_ALIAS(SharedData, SharedData, bool, InMapMenu)
	ORG_SHARED_ALIAS(SharedData, SharedData, bool, HideSky)
	ORG_SHARED_ALIAS(SharedData, SharedData, float, MipBias)
	ORG_SHARED_ALIAS(SharedData, SharedData, float, WaterSystemHeight)
	ORG_SHARED_ALIAS(SharedData, SharedData, float, RefractionScale)
	ORG_SHARED_ALIAS(SharedData, SharedData, float, PBRMetalReflectionScale)
	ORG_SHARED_ALIAS(SharedData, SharedData, float, PBRMetalHighlightScale)
	ORG_SHARED_ALIAS(SharedData, SharedData, uint, HasDirectionalShadows)
	ORG_SHARED_ALIAS(SharedData, SharedData, float, VolumetricLightingSaturation)
	ORG_SHARED_ALIAS(SharedData, SharedData, float, VolumetricLightingReserved)
	ORG_SHARED_ALIAS(SharedData, SharedData, float, SSSHumanMaleIntensity)
	ORG_SHARED_ALIAS(SharedData, SharedData, float, SSSHumanMaleSaturation)
	ORG_SHARED_ALIAS(SharedData, SharedData, float, SSSHumanMaleBrightness)
	ORG_SHARED_ALIAS(SharedData, SharedData, float, SSSHumanMaleBaseSaturation)
	ORG_SHARED_ALIAS(SharedData, SharedData, float, SSSHumanFemaleIntensity)
	ORG_SHARED_ALIAS(SharedData, SharedData, float, SSSHumanFemaleSaturation)
	ORG_SHARED_ALIAS(SharedData, SharedData, float, SSSHumanFemaleBrightness)
	ORG_SHARED_ALIAS(SharedData, SharedData, float, SSSHumanFemaleBaseSaturation)
	ORG_SHARED_ALIAS(SharedData, SharedData, uint, VolumetricShadowsEnabled)
	ORG_SHARED_ALIAS(SharedData, SharedData, float, VolumetricLightingOpacity)
	ORG_SHARED_ALIAS(SharedData, SharedData, float4, AmbientSHR)
	ORG_SHARED_ALIAS(SharedData, SharedData, float4, AmbientSHG)
	ORG_SHARED_ALIAS(SharedData, SharedData, float4, AmbientSHB)
	ORG_SHARED_ALIAS(SharedData, SharedData, float4, VRFoveationData0)
	ORG_SHARED_ALIAS(SharedData, SharedData, float4, VRFoveationModes)
	ORG_SHARED_ALIAS(SharedData, SharedData, float4, VRFoveationCenterOffsets)
	ORG_SHARED_ALIAS(SharedData, SharedData, float4, VolumetricLightingCustomColor)
	ORG_SHARED_ALIAS(SharedData, SharedData, float4, VolumetricLightingClarity)

	struct GrassLightingSettings
	{
		float Glossiness;
		float SpecularStrength;
		float SubsurfaceScatteringAmount;
		ORG_SHARED_BOOL OverrideComplexGrassSettings;

		float BasicGrassBrightness;
		ORG_SHARED_BOOL EnableWrappedLighting;
		float ComplexGrassThreshold;
		uint Enabled;
		uint EnableNewLightingModel;
		float PBRWrappedLightingAmount;
		float SubsurfaceBalance;
		float CanopyOcclusion;
		float ClumpShading;
		uint3 padding;
	};

	struct CPMSettings
	{
		ORG_SHARED_BOOL EnableComplexMaterial;
		ORG_SHARED_BOOL EnableParallax;
		ORG_SHARED_BOOL EnableTerrainParallax;
		ORG_SHARED_BOOL EnableHeightBlending;
		ORG_SHARED_BOOL EnableShadows;
		ORG_SHARED_BOOL EnableParallaxWarpingFix;
		float ParallaxStrength;
		ORG_SHARED_BOOL EnableTerrainShadowFix;
	};

	struct CubemapCreatorSettings
	{
		uint Enabled;
		float MaxMipLevel;
		float2 pad0;

		float4 CubemapColor;
	};

	struct TerraOccSettings
	{
		ORG_SHARED_BOOL EnableTerrainShadow;
		float3 Scale;
		float2 ZRange;
		float2 Offset;
		float ZBlur;
		float3 pad0;
	};

	struct LightLimitFixSettings
	{
		uint EnableLightsVisualisation;
		uint LightsVisualisationMode;
		uint ContactShadowFlags;
		uint ContactShadowParams;
		uint3 ClusterSize;
		uint ClusteredLightFlags;
	};

	struct WetnessEffectsSettings
	{
		row_major float4x4 OcclusionViewProj;

		float Time;
		float Raining;
		float Wetness;
		float PuddleWetness;

		ORG_SHARED_BOOL EnableWetnessEffects;
		float MaxRainWetness;
		float MaxPuddleWetness;
		float MaxShoreWetness;

		uint ShoreRange;
		float PuddleRadius;
		float PuddleMaxAngle;
		float PuddleMinWetness;

		float MinRainWetness;
		float SkinWetness;
		float WeatherTransitionSpeed;
		ORG_SHARED_BOOL EnableRaindropFx;

		ORG_SHARED_BOOL EnableSplashes;
		ORG_SHARED_BOOL EnableRipples;
		uint EnableVanillaRipples;
		float RaindropFxRange;

		float RaindropGridSizeRcp;
		float RaindropIntervalRcp;
		float RaindropChance;
		float SplashesLifetime;

		float SplashesStrength;
		float SplashesMinRadius;
		float SplashesMaxRadius;
		float RippleStrength;

		float RippleRadius;
		float RippleBreadth;
		float RippleLifetimeRcp;
		float pad0;
	};

	struct WetternessSettings
	{
		row_major float4x4 OcclusionViewProj;

		float Time;
		float Raining;
		float Wetness;
		float PuddleWetness;

		uint EnableWetnessEffects;
		float MaxRainWetness;
		float MaxPuddleWetness;
		float MaxShoreWetness;

		uint ShoreRange;
		float PuddleRadius;
		float PuddleMaxAngle;
		float PuddleMinWetness;

		float MinRainWetness;
		float SkinWetness;
		float PuddleLayout;
		float StoneDryingMultiplier;
		float DirtDryingMultiplier;
		float GrassDryingMultiplier;
		uint EnableRaindropFx;

		uint EnableSplashes;
		uint EnableRipples;
		uint EnableModernWetReflection;
		uint EnableLegacyWetReflection;
		float WetIndirectSpecularScale;
		float RaindropFxRange;

		float RaindropGridSizeRcp;
		float RaindropIntervalRcp;
		float RaindropChance;
		float SplashesLifetime;

		float SplashesStrength;
		float SplashesMinRadius;
		float SplashesMaxRadius;
		float RippleStrength;

		float RippleRadius;
		float RippleBreadth;
		float RippleLifetimeRcp;
		float PostRainPuddleWaterStrength;

		float RaindropTransitionFalloff;
		float WetDarkeningStrength;
		float WetHighlightReduction;
		uint EnableForwardReflectionBias;
		uint EnableVanillaReflectionCompensation;
		float WetFilmSpecularFloorScale;
		float ShorePersistentDarkeningStrength;
		uint PackedPostRainControl;
		uint PackedRainReflectionControl;
		// View-depth fade/cull range for dev-style wetness distance fading, in game units.
		uint WetnessDistanceFadeRangePacked;
		float RainContactWetnessScale;

		float GrassWetnessPhase;
		float NightFactor;
		float GrassWetDarkeningStrength;
		uint PuddleMaskMode;
	};

	struct SkylightingSettings
	{
		row_major float4x4 OcclusionViewProj;
		float4 OcclusionSHBasis4Pi;

		float3 PosOffset;  // cell origin in camera model space
		uint PosOffsetPadding;
		uint3 ArrayOrigin;  // xyz: array origin
		uint Enabled;
		int4 ValidMargin;
		uint3 ArrayDims;
		float ProbeFieldSize;

		float MinDiffuseVisibility;
		float MinSpecularVisibility;
		uint ProbeUpdateSliceStart;
		uint ProbeUpdateSliceCount;
		uint ShadowDataAvailable;
		uint AccumulateOcclusion;
		uint2 ShadowDataPadding;
		row_major float4x4 ZenithViewProj;
		float3 ZenithOffset;
		uint ZenithValid;
	};

	struct CloudShadowsSettings
	{
		float Opacity;
		uint Enabled;
		float2 pad0;
	};

	struct LODBlendingSettings
	{
		float LODTerrainBrightness;
		float LODObjectBrightness;
		float LODObjectSnowBrightness;
		uint Flags;
		float LODTerrainGamma;
		float LODObjectGamma;
		float LODObjectSnowGamma;
		float WaterReflectionStrength;
	};

	struct HairSpecularSettings
	{
		uint Enabled;
		float HairGlossiness;
		float SpecularMult;
		float DiffuseMult;
		uint EnableTangentShift;
		float PrimaryTangentShift;
		float SecondaryTangentShift;
		float HairSaturation;
		float SpecularIndirectMult;
		float DiffuseIndirectMult;
		float BaseColorMult;
		float Transmission;
		uint EnableSelfShadow;
		float SelfShadowStrength;
		float SelfShadowExponent;
		float SelfShadowScale;
		uint HairMode;  // 0: Kajiya-Kay, 1: Marschner
		uint3 pad;
	};

	/** @brief Terrain Variation feature settings. */
	struct TerrainVariationSettings
	{
		uint enableLODTerrainTilingFix;  ///< 1 = apply variation to LOD terrain.
		uint enableMeshSupport;          ///< 1 = apply variation to eligible meshes.
		uint2 pad;
	};

	struct IBLSettings
	{
		uint EnableIBL;
		uint PreserveFogLuminance;
		uint pad0;
		float DALCAmount;
		float EnvIBLScale;
		float SkyIBLScale;
		float EnvIBLSaturation;
		float SkyIBLSaturation;
		float FogAmount;
		uint DALCMode;  // 0: Luminance Ratio, 1: Color Ratio, 2: DALC + Sky, 3: DALC + Sky (Directional)
		uint DisableInInteriors;
		uint EnableStaticIBL;
	};

	struct ExtendedTranslucencySettings
	{
		uint MaterialModel;  // [0,1,2,3] The MaterialModel
		float Reduction;     // [0, 1.0] The factor to reduce the transparency to matain the average transparency [0,1]
		float Softness;      // [0, 2.0] The soft remap upper limit [0,2]
		float Strength;      // [0, 1.0] The inverse blend weight of the effect
	};

	struct AdaptiveBalanceAppearanceSettings
	{
		float directionalSaturation;
		float directionalCurve;
		float ambientSaturation;
		float fogBrightness;
		float3 directionalTint;
		float cloudOpacity;
		float3 fogTint;
		float starsIntensity;
		float3 cloudTint;
		float starsCurve;
		float3 skyTopTint;
		float skyTopIntensity;
		float3 skyMiddleTint;
		float skyMiddleIntensity;
		float3 skyHorizonTint;
		float skyHorizonIntensity;
		float skyTopCurve;
		float skyMiddleCurve;
		float skyHorizonCurve;
		float skyStaticCurve;
		float3 skyStaticTint;
		float lightSpriteIntensity;
		float lightSpriteCurve;
		float particleIntensity;
		float particleDirectionalInfluence;
		float particleAmbientInfluence;
		float particlePointInfluence;
		float cloudShadowStrength;
		float godrayIntensity;
		float godrayOpacity;
		float3 godrayTint;
		float godrayTintAmount;
		float godraySaturation;
		float eyeSpecularBrightness;
		float eyeBrightness;
		float auroraIntensity;
		float auroraCurve;
		float moonCurve;
		float moonEdgeTrim;
		float auroraSaturation;
		float sceneGammaOffset;
		float ambientGammaOffset;
		float directionalGammaOffset;
		float pointLightGammaOffset;
		float linearPointLightSaturation;
		float linearPointLightGammaOffset;
		float spotlightSaturation;
		float spotlightGammaOffset;
		float linearSpotlightSaturation;
		float linearSpotlightGammaOffset;
		float omnidirectionalBulbSaturation;
		float omnidirectionalBulbGammaOffset;
		float linearOmnidirectionalBulbSaturation;
		float linearOmnidirectionalBulbGammaOffset;
		float emissiveSaturation;
		float emissiveGammaOffset;
		float glowmapSaturation;
		float glowmapGammaOffset;
		float effectLightingSaturation;
		float effectLightingGammaOffset;
		float effectSaturation;
		float effectGammaOffset;
		float skyStaticSaturation;
		float skyStaticGammaOffset;
		float sunGlareSaturation;
		float sunGlareGammaOffset;
		float fogSaturation;
		float volumetricIntensity;
		float volumetricSaturation;
		float nonlinearPointLightSaturation;
		uint pointLightColorEnabled;
		float utilityPadding;
	};

	struct AdaptiveBalanceSettings
	{
		float skyBrightness;
		float directionalLightMult;
		float pointLightMult;
		float linearPointLightMult;
		float spotlightMult;
		float linearSpotlightMult;
		float omnidirectionalBulbMult;
		float linearOmnidirectionalBulbMult;
		float skySaturation;
		float ambientMult;
		float contrast;
		float saturation;
		float cloudBrightness;
		float cloudSaturation;
		float fogIntensity;
		float sunGlareIntensity;
		uint useAmbientEffectLighting;
		float skyStaticTransparency;
		float effectBrightness;
		float skyStaticBrightness;
		float pointLightSaturation;
		float fireIntensity;
		float fireSaturation;
		float fireCurve;
		float pointLightCurve;
		float moonReflectionStrength;
		float2 padding;
		AdaptiveBalanceAppearanceSettings appearance;
		float3 imageSpaceTintColor;
		float imageSpaceTintAmount;
	};

	struct LinearLightingSettings
	{
		uint enableLinearLighting;
		uint isDirLightLinear;
		float dirLightMult;
		float lightGamma;
		float colorGamma;
		float emitColorGamma;
		float glowmapGamma;
		float ambientGamma;
		float fogGamma;
		float fogAlphaGamma;
		float effectGamma;
		float effectAlphaGamma;
		float skyGamma;
		float waterGamma;
		float vlGamma;
		float ambientMult;
		float vanillaDiffuseColorMult;
		float emitColorMult;
		float glowmapMult;
		float effectLightingMult;
		float membraneEffectMult;
		float bloodEffectMult;
		float projectedEffectMult;
		float deferredEffectMult;
		float otherEffectMult;
		uint enableAdaptiveBrightnessColorAdjustments;
		float cloudGamma;
		uint pad0;
	};

	struct TerrainBlendingSettings
	{
		uint Enabled;
		float TerrainCullDistance;
		float BlendStrength;
		uint LandscapeSeams;
	};

	struct TruePBRSettings
	{
		float VertexAOStrength;
		uint Enabled;
		uint2 pad;
	};

	struct FoliageLightingSettings
	{
		uint EnableFoliageScattering;
		uint EnableFoliageAmbientBoost;
		uint EnableFoliageAmbientFlip;
		float FoliageAmbientAmount;
		uint EnableGrassScattering;
		uint3 pad;
	};

	struct UnifiedWaterSettings
	{
		float ShallowWaterStrength;
		float ShoreContactMinFadePixels;
		float ShoreDepthBlendRangeUnits;
		float ShallowSurfaceDepthRangeUnits;
		float3 WaterTintColor;
		float WaterTintStrength;
	};

	struct WaterAppearanceSettings
	{
		uint Enabled;
		float WaterBrightness;
		float GlobalReflectionAmount;
		float RefractionAmount;

		float SunSpecularMultiplier;
		float WaveAmplitude;
		float FresnelMin;
		float FresnelMax;

		float Muddiness;
		float CausticsStrength;
		float CausticsTiling;
		float CausticsSpeed;
		float CausticsDispersion;
		float ParallaxStrength;
		uint ParallaxQuality;
		float pad;
	};

	struct BloomSettings
	{
		uint Enabled;
		float EnhancementIntensity;
		float HaloRadius;
		float HaloSpread;

		float BloomSaturation;
		float3 BloomTint;
		float CompressionThreshold;
		float CompressionCeiling;
		float BlendWeight;
		float pad;
	};

#	if defined(SNOW_COVER) && defined(PSHADER)
	struct SnowCoverSettings
	{
		float Month;
		float TimeSnowing;
		float SnowingDensity;
		float SeasonalAltitude;

		uint EnableExpensiveFoliage;
		float SnowHeightOffset;
		uint2 pad;

		float RooftopSnow;
		float RooftopHeight;
		float RooftopExposure;
		uint rooftopPad;

		uint EnableGlints;
		uint EnableRooftops;
		uint EnableFoliageTint;
		uint EnableBoundsCulling;

		uint EnableSnowCover;
		uint AffectGrassTint;
		uint AffectTreeTint;
		float FoliageHeightOffset;

		float UVScale;
		float peakMainAngle;
		float peakAltAngle;
		float minAngle;

		float maxAngle;
		float mainSpec;
		float altSpec;
		float mapZscale;

		float2 mapScale;
		float2 mapOffset;

		float4 Glint;
		float4 MainTint;
		float4 AltTint;

		float BlendSmoothness;
		float WeatherFadeStart;
		float WeatherFadeEnd;
		float ObjectFadeStart;

		float ObjectFadeEnd;
		float ObjectFadeAmount;
		uint LandscapeSnowColorMask;
		uint SnowfallOnly;

		uint FireMeltCount;
		float FireMeltStrength;
		float FireMeltRadiusScale;
		uint pad3;
		float4 FireMeltSpheres[8];
	};
#		if defined(WETTERNESS)
	struct SnowMeltSettings
	{
		uint count;
		uint enabled;
		uint unchangedFireMask;
		uint padding;
		float4 lightDryingHours;
		float4 heavyDryingHours;
		float4 states[32];
		uint4 fireParameters[32];
		float4 fires[256];
		float4 lightDryingAges[32];
		float4 heavyDryingAges[32];
		float4 maximumState;
	};
#		endif
#	endif

	struct SkinData
	{
		float4 skinParams;
		float4 skinParams2;
		float4 skinDetailParams;
		float4 sssParams;
		float4 fuzzParams;
		float4 physicalParams;
		float4 wetParams;
		float wetResponse;
		float3 noMapTransmissionProfile;
	};

	ORG_SHARED_CBUFFER(FeatureData, FeatureData, 6)
	{
		GrassLightingSettings NSCB(SharedData, grassLightingSettings);
		CPMSettings NSCB(SharedData, extendedMaterialSettings);
		CubemapCreatorSettings NSCB(SharedData, cubemapCreatorSettings);
		TerraOccSettings NSCB(SharedData, terraOccSettings);
		LightLimitFixSettings NSCB(SharedData, lightLimitFixSettings);
		WetnessEffectsSettings NSCB(SharedData, wetnessEffectsSettings);
		WetternessSettings NSCB(SharedData, wetternessSettings);
		SkylightingSettings NSCB(SharedData, skylightingSettings);
		CloudShadowsSettings NSCB(SharedData, cloudShadowsSettings);
		LODBlendingSettings NSCB(SharedData, lodBlendingSettings);
		HairSpecularSettings NSCB(SharedData, hairSpecularSettings);
		TerrainVariationSettings NSCB(SharedData, terrainVariationSettings);
		IBLSettings NSCB(SharedData, iblSettings);
		ExtendedTranslucencySettings NSCB(SharedData, extendedTranslucencySettings);
		AdaptiveBalanceSettings NSCB(SharedData, adaptiveBalanceSettings);
		LinearLightingSettings NSCB(SharedData, linearLightingSettings);
		TerrainBlendingSettings NSCB(SharedData, terrainBlendingSettings);
		TruePBRSettings NSCB(SharedData, truePBRSettings);
		FoliageLightingSettings NSCB(SharedData, foliageLightingSettings);
		UnifiedWaterSettings NSCB(SharedData, unifiedWaterSettings);
		WaterAppearanceSettings NSCB(SharedData, waterAppearanceSettings);
		BloomSettings NSCB(SharedData, bloomSettings);
		SkinData NSCB(SharedData, skinData);
#	if defined(SNOW_COVER) && defined(PSHADER)
		SnowCoverSettings NSCB(SharedData, snowCoverSettings);
#		if defined(WETTERNESS)
		SnowMeltSettings NSCB(SharedData, snowMeltSettings);
#		endif
#	endif
	};
	ORG_SHARED_VIEW(FeatureData)
	ORG_SHARED_ALIAS(FeatureData, SharedData, GrassLightingSettings, grassLightingSettings)
	ORG_SHARED_ALIAS(FeatureData, SharedData, CPMSettings, extendedMaterialSettings)
	ORG_SHARED_ALIAS(FeatureData, SharedData, CubemapCreatorSettings, cubemapCreatorSettings)
	ORG_SHARED_ALIAS(FeatureData, SharedData, TerraOccSettings, terraOccSettings)
	ORG_SHARED_ALIAS(FeatureData, SharedData, LightLimitFixSettings, lightLimitFixSettings)
	ORG_SHARED_ALIAS(FeatureData, SharedData, WetnessEffectsSettings, wetnessEffectsSettings)
	ORG_SHARED_ALIAS(FeatureData, SharedData, WetternessSettings, wetternessSettings)
	ORG_SHARED_ALIAS(FeatureData, SharedData, SkylightingSettings, skylightingSettings)
	ORG_SHARED_ALIAS(FeatureData, SharedData, CloudShadowsSettings, cloudShadowsSettings)
	ORG_SHARED_ALIAS(FeatureData, SharedData, LODBlendingSettings, lodBlendingSettings)
	ORG_SHARED_ALIAS(FeatureData, SharedData, HairSpecularSettings, hairSpecularSettings)
	ORG_SHARED_ALIAS(FeatureData, SharedData, TerrainVariationSettings, terrainVariationSettings)
	ORG_SHARED_ALIAS(FeatureData, SharedData, IBLSettings, iblSettings)
	ORG_SHARED_ALIAS(FeatureData, SharedData, ExtendedTranslucencySettings, extendedTranslucencySettings)
	ORG_SHARED_ALIAS(FeatureData, SharedData, AdaptiveBalanceSettings, adaptiveBalanceSettings)
	ORG_SHARED_ALIAS(FeatureData, SharedData, LinearLightingSettings, linearLightingSettings)
	ORG_SHARED_ALIAS(FeatureData, SharedData, TerrainBlendingSettings, terrainBlendingSettings)
	ORG_SHARED_ALIAS(FeatureData, SharedData, TruePBRSettings, truePBRSettings)
	ORG_SHARED_ALIAS(FeatureData, SharedData, FoliageLightingSettings, foliageLightingSettings)
	ORG_SHARED_ALIAS(FeatureData, SharedData, UnifiedWaterSettings, unifiedWaterSettings)
	ORG_SHARED_ALIAS(FeatureData, SharedData, WaterAppearanceSettings, waterAppearanceSettings)
	ORG_SHARED_ALIAS(FeatureData, SharedData, BloomSettings, bloomSettings)
	ORG_SHARED_ALIAS(FeatureData, SharedData, SkinData, skinData)
#	if defined(SNOW_COVER) && defined(PSHADER)
	ORG_SHARED_ALIAS(FeatureData, SharedData, SnowCoverSettings, snowCoverSettings)
#		if defined(WETTERNESS)
	ORG_SHARED_ALIAS(FeatureData, SharedData, SnowMeltSettings, snowMeltSettings)
#		endif
#	endif

	static const uint LOD_BLENDING_FLAG_DISABLE_TERRAIN_VERTEX_COLORS = 1u;
	static const uint LOD_BLENDING_FLAG_ENABLED = 2u;

	bool IsLODBlendingEnabled()
	{
		return (lodBlendingSettings.Flags & LOD_BLENDING_FLAG_ENABLED) != 0;
	}

	bool ShouldDisableTerrainVertexColors()
	{
		return IsLODBlendingEnabled() &&
		       (lodBlendingSettings.Flags & LOD_BLENDING_FLAG_DISABLE_TERRAIN_VERTEX_COLORS) != 0;
	}

	Texture2D<float4> DepthTexture : register(t17);

	// Get a int3 to be used as texture sample coord. [0,1] in uv space
	int3 ConvertUVToSampleCoord(float2 uv, uint a_eyeIndex)
	{
		uv = Stereo::ConvertToStereoUV(uv, a_eyeIndex);
		uv = FrameBuffer::GetDynamicResolutionAdjustedScreenPosition(uv);
		return int3(uv * BufferDim.xy, 0);
	}

	// Get a raw depth from the depth buffer. [0,1] in uv space
	float GetDepth(float2 uv, uint a_eyeIndex = 0)
	{
		return DepthTexture.Load(ConvertUVToSampleCoord(uv, a_eyeIndex)).x;
	}

	float GetScreenDepth(float depth)
	{
#	ifdef REVERSE_Z
		return CameraData.w / (CameraData.y + depth * CameraData.z);
#	else
		return (CameraData.w / (-depth * CameraData.z + CameraData.x));
#	endif
	}

	float4 GetScreenDepths(float4 depths)
	{
#	ifdef REVERSE_Z
		return CameraData.w / (CameraData.y + depths * CameraData.z);
#	else
		return (CameraData.w / (-depths * CameraData.z + CameraData.x));
#	endif
	}

	float GetScreenDepth(float2 uv, uint a_eyeIndex = 0)
	{
		float depth = GetDepth(uv, a_eyeIndex);
		return GetScreenDepth(depth);
	}

	// Position and returned water height use the current eye's camera-relative frame.
	// The shared 5x5 tile grid and stored heights are centered on eye 0.
	float4 GetWaterData(float3 worldPosition, uint eyeIndex = 0)
	{
		float2 absolutePosition = worldPosition.xy + FrameBuffer::CameraPosAdjust[eyeIndex].xy;
		int2 cellInt = (int2)(floor(absolutePosition / 4096.0) - floor(FrameBuffer::CameraPosAdjust[0].xy / 4096.0)) + 2;

		uint waterTile = (uint)clamp(cellInt.x + (cellInt.y * 5), 0, 24);  // remap xy to 0-24

		float4 waterData = float4(1.0, 1.0, 1.0, -2147483648);

		[flatten] if (cellInt.x < 5 && cellInt.x >= 0 && cellInt.y < 5 && cellInt.y >= 0)
			waterData = WaterData[waterTile];

		// Correct .w from eye-0 camera-relative Z to the current eye's camera-relative Z.
		// No-op when eyeIndex == 0 (both terms are identical).
		waterData.w += FrameBuffer::CameraPosAdjust[0].z - FrameBuffer::CameraPosAdjust[eyeIndex].z;

		return waterData;
	}

	float3 GetAmbient(float3 normal)
	{
		return SphericalHarmonics::Unproject(AmbientSHR, AmbientSHG, AmbientSHB, normal);
	}

#endif  // PSHADER
}
#endif  // __SHARED_DATA_DEPENDENCY_HLSL__
