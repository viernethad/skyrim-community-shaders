#if defined(CS_ORG_BINDLESS)
#	include "Common/OrgResources.hlsli"

// One dispatch's values: ScreenSpaceShadows::RaymarchCB, then the camera values of SharedData. Must match RaymarchConstants in
// ORGScreenSpaceShadows.cpp.
struct RaymarchConstants
{
	float4 LightCoordinate;
	int2 WaveOffset;
	float FarDepthValue;
	float NearDepthValue;
	float2 InvDepthTextureSize;
	float2 DynamicRes;
	uint DynamicSampleCount;
	uint DynamicReadCount;
	float2 pad0;
	float4 FoveatedData0;
	float4 FoveatedCenterOffset;
	float SurfaceThickness;
	float BilinearThreshold;
	float ShadowContrast;
	uint Enable;
	uint SampleCount;
	float VRBaseSamplesAtReference;
	float VRCullDistance;
	uint EnableFoveated;
	float4 CameraData;
};

// The depth and shadow textures' handles and the sampler's, then the latch region of this dispatch.
#	if defined(TERRAIN_BLENDING)
#		define RAYMARCH_DEPTH_TEXTURE Texture2D<float>
#	else
#		define RAYMARCH_DEPTH_TEXTURE Texture2D<SCENE_DEPTH_FORMAT>
#	endif
#	define RAYMARCH_RESOURCES(X)                          \
		X(SRV, RAYMARCH_DEPTH_TEXTURE, DepthTexture, 0)    \
		X(UAV, RWTexture2D<unorm float>, OutputTexture, 0) \
		X(SAMPLER, SamplerState, PointBorderSampler, 0)    \
		X(LATCH, RaymarchConstants, PerFrame, 1)
ORG_PUSH_BLOCK(RAYMARCH_RESOURCES(ORG_HANDLE))
#endif

#include "Common/ReverseZ.hlsli"

#if defined(CS_ORG_BINDLESS)
RAYMARCH_RESOURCES(ORG_RESOURCE)

static const float4 LightCoordinate = PerFrame.LightCoordinate;
static const int2 WaveOffset = PerFrame.WaveOffset;
static const float FarDepthValue = PerFrame.FarDepthValue;
static const float NearDepthValue = PerFrame.NearDepthValue;
static const float2 InvDepthTextureSize = PerFrame.InvDepthTextureSize;
static const float2 DynamicRes = PerFrame.DynamicRes;
static const uint DynamicSampleCount = PerFrame.DynamicSampleCount;
static const uint DynamicReadCount = PerFrame.DynamicReadCount;
static const float4 FoveatedData0 = PerFrame.FoveatedData0;
static const float4 FoveatedCenterOffset = PerFrame.FoveatedCenterOffset;
static const float SurfaceThickness = PerFrame.SurfaceThickness;
static const float BilinearThreshold = PerFrame.BilinearThreshold;
static const float ShadowContrast = PerFrame.ShadowContrast;
static const float VRCullDistance = PerFrame.VRCullDistance;

namespace SharedData
{
	/** @brief SharedData.hlsli's GetScreenDepth, whose constant buffer the graph does not bind. */
	float GetScreenDepth(float depth)
	{
#	ifdef REVERSE_Z
		return PerFrame.CameraData.w / (PerFrame.CameraData.y + depth * PerFrame.CameraData.z);
#	else
		return PerFrame.CameraData.w / (-depth * PerFrame.CameraData.z + PerFrame.CameraData.x);
#	endif
	}
}
#else
#	include "Common/SharedData.hlsli"
#endif

#include "ScreenSpaceShadows/bend_sss_gpu.hlsli"

#if !defined(CS_ORG_BINDLESS)
// Match bend_sss_gpu.hlsli's struct field types for assignment compatibility.
// TERRAIN_BLENDING ON  -> R32_FLOAT (no unorm). OFF -> R24_UNORM_X8_TYPELESS (unorm).
#if defined(TERRAIN_BLENDING)
Texture2D<float> DepthTexture : register(t0);  // Depth Buffer Texture (R32_FLOAT)
#else
Texture2D<SCENE_DEPTH_FORMAT> DepthTexture : register(t0);  // Depth Buffer Texture (R24_UNORM_X8_TYPELESS)
#endif
RWTexture2D<unorm float> OutputTexture : register(u0);  // Output screen-space shadow buffer (typically single-channel, 8bit)
SamplerState PointBorderSampler : register(s0);         // A point sampler, with Wrap Mode set to Clamp-To-Border-Color (D3D12_TEXTURE_ADDRESS_MODE_BORDER), and Border Color set to "FarDepthValue" (typically zero), or some other far-depth value out of DepthBounds.
														// If you have issues where invalid shadows are appearing from off-screen, it is likely that this sampler is not correctly setup
cbuffer PerFrame : register(b1)
{
	// Runtime data returned from BuildDispatchList():
	float4 LightCoordinate;  // Values stored in DispatchList::LightCoordinate_Shader by BuildDispatchList()
	int2 WaveOffset;         // Values stored in DispatchData::WaveOffset_Shader by BuildDispatchList()

	// Renderer Specific Values:
	float FarDepthValue;   // Set to the Depth Buffer Value for the far clip plane, as determined by renderer projection matrix setup (typically 0).
	float NearDepthValue;  // Set to the Depth Buffer Value for the near clip plane, as determined by renderer projection matrix setup (typically 1).

	// Sampling data:
	float2 InvDepthTextureSize;  // Inverse of the texture dimensions for 'DepthTexture' (used to convert from pixel coordinates to UVs)
								 // If 'PointBorderSampler' is an Unnormalized sampler, then this value can be hard-coded to 1.
								 // The 'USE_HALF_PIXEL_OFFSET' macro might need to be defined if sampling at exact pixel coordinates isn't precise (e.g., if odd patterns appear in the shadow).

	float2 DynamicRes;
	uint DynamicSampleCount;
	uint DynamicReadCount;
	float2 pad0;
	float4 FoveatedData0;  // x=centerScale, y=centerFeather, z=centerHorizontalScale, w=enabled
	float4 FoveatedCenterOffset;

	float SurfaceThickness;
	float BilinearThreshold;
	float ShadowContrast;
	uint Enable;
	uint SampleCount;
	float VRBaseSamplesAtReference;
	float VRCullDistance;
	uint EnableFoveated;
};
#endif

[numthreads(WAVE_SIZE, 1, 1)] void main(
	int3 groupID : SV_GroupID,
	int groupThreadID : SV_GroupThreadID) {
	DispatchParameters parameters;
	parameters.SetDefaults();

	parameters.LightCoordinate = LightCoordinate;
	parameters.WaveOffset = WaveOffset;
	parameters.FarDepthValue = FarDepthValue;
	parameters.NearDepthValue = NearDepthValue;
	parameters.InvDepthTextureSize = InvDepthTextureSize;
	parameters.DepthTexture = DepthTexture;
	parameters.OutputTexture = OutputTexture;
	parameters.PointBorderSampler = PointBorderSampler;

	parameters.SurfaceThickness = SurfaceThickness;
	parameters.BilinearThreshold = BilinearThreshold;
	parameters.ShadowContrast = ShadowContrast;
	parameters.VRCullDistance = VRCullDistance;

	parameters.DynamicRes = DynamicRes;
	parameters.DynamicSampleCount = DynamicSampleCount;
	parameters.DynamicReadCount = DynamicReadCount;
	parameters.FoveatedCenterScale = FoveatedData0.x;
	parameters.FoveatedCenterFeather = FoveatedData0.y;
	parameters.FoveatedCenterHorizontalScale = FoveatedData0.z;
	parameters.FoveatedCenterOffset = FoveatedCenterOffset.xy;
	parameters.FoveatedEnabled = FoveatedData0.w > 0.5;

	// Disabled in VR: depth bias causes subtle shadow shifting at stereo seams on camera motion.
	parameters.UsePrecisionOffset = false;

	WriteScreenSpaceShadow(parameters, groupID, groupThreadID);
}
