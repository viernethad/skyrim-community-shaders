// Stereo reproject for view-independent SSGI outputs.

#if defined(CS_ORG_BINDLESS)
#	define ORG_SHARED_CONSTANTS
#	include "Common/OrgResources.hlsli"

#	define REPROJECT_RESOURCES(X)                      \
		X(SHARED, ConstantBuffer, Shared, 0)           \
		X(EXTERN_LATCH, SSGIConstants, SsgiFrame, 1)   \
		X(EXTERN, SamplerState, samplerPointClamp, 0)  \
		X(EXTERN, SamplerState, samplerLinearClamp, 1) \
		X(SRV, Texture2D<float>, srcDepth, 0)          \
		X(SRV, Texture2D<float>, srcAo, 1)             \
		X(SRV, Texture2D<float4>, srcIlY, 2)           \
		X(SRV, Texture2D<float2>, srcIlCoCg, 3)        \
		X(UAV, RWTexture2D<float>, outAo, 0)           \
		X(UAV, RWTexture2D<float4>, outIlY, 1)         \
		X(UAV, RWTexture2D<float2>, outIlCoCg, 2)
ORG_PUSH_BLOCK(REPROJECT_RESOURCES(ORG_HANDLE))
#endif

#include "Common/FrameBuffer.hlsli"
#include "Common/VR.hlsli"
#include "ScreenSpaceGI/StereoReproject.hlsli"
#include "ScreenSpaceGI/common.hlsli"

#if defined(CS_ORG_BINDLESS)
REPROJECT_RESOURCES(ORG_RESOURCE)
#else
Texture2D<float> srcDepth : register(t0);
Texture2D<float> srcAo : register(t1);
#ifdef GI
Texture2D<float4> srcIlY : register(t2);
Texture2D<float2> srcIlCoCg : register(t3);
#endif

RWTexture2D<float> outAo : register(u0);
#ifdef GI
RWTexture2D<float4> outIlY : register(u1);
RWTexture2D<float2> outIlCoCg : register(u2);
#endif
#endif

void Passthrough(uint2 dtid)
{
	outAo[dtid] = srcAo[dtid];
#ifdef GI
	outIlY[dtid] = srcIlY[dtid];
	outIlCoCg[dtid] = srcIlCoCg[dtid];
#endif
}

[numthreads(8, 8, 1)] void main(uint2 dtid : SV_DispatchThreadID) {
	const float2 outFrameDim = OUT_FRAME_DIM;
	if (any(dtid >= uint2(outFrameDim)))
		return;

#if !defined(CS_ORG_BINDLESS)  // The render graph has no copy of the game's stereo constants and always draws two eyes.
	if (StereoEnabled == 0) {
		Passthrough(dtid);
		return;
	}
#endif

	const float2 frameScale = FrameDim * RcpTexDim;
	float2 uv = (dtid + 0.5) / outFrameDim;
	uint eyeIndex = Stereo::GetEyeIndexFromTexCoord(uv);

	if (eyeIndex == 0) {
		Passthrough(dtid);
		return;
	}

	float depth = srcDepth.SampleLevel(samplerPointClamp, uv * frameScale, RES_MIP);
	int2 otherPx;
	if (GIReprojectsCleanly(uv, depth, eyeIndex, srcDepth, frameScale, otherPx)) {
		outAo[dtid] = srcAo[otherPx];
#ifdef GI
		outIlY[dtid] = srcIlY[otherPx];
		outIlCoCg[dtid] = srcIlCoCg[otherPx];
#endif
	} else {
		Passthrough(dtid);
	}
}
