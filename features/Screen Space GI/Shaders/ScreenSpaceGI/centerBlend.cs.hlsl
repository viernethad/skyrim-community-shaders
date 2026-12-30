#if defined(CS_ORG_BINDLESS)
#	define ORG_SHARED_CONSTANTS
#	include "Common/OrgResources.hlsli"

#	define CENTER_BLEND_RESOURCES(X)                   \
		X(SHARED, ConstantBuffer, Shared, 0)           \
		X(EXTERN_LATCH, SSGIConstants, SsgiFrame, 1)   \
		X(EXTERN, SamplerState, samplerPointClamp, 0)  \
		X(EXTERN, SamplerState, samplerLinearClamp, 1) \
		X(SRV, Texture2D<half>, srcBaseAo, 0)          \
		X(SRV, Texture2D<half>, srcCenterAo, 4)        \
		X(UAV, RWTexture2D<half>, outAo, 0)
ORG_PUSH_BLOCK(CENTER_BLEND_RESOURCES(ORG_HANDLE))
#endif

#include "ScreenSpaceGI/common.hlsli"

#if defined(CS_ORG_BINDLESS)
CENTER_BLEND_RESOURCES(ORG_RESOURCE)
#else
Texture2D<half> srcBaseAo : register(t0);
Texture2D<half> srcCenterAo : register(t4);

RWTexture2D<half> outAo : register(u0);
#endif

[numthreads(8, 8, 1)] void main(const uint2 dtid : SV_DispatchThreadID)
{
	const uint2 dispatchOffset = uint2(CenterDispatchOffsetX, CenterDispatchOffsetY);
	const uint2 dispatchSize = uint2(CenterDispatchSizeX, CenterDispatchSizeY);
	if (any(dtid >= dispatchSize))
		return;
	const uint2 pxCoord = dtid + dispatchOffset;

	const float2 uv = (pxCoord + 0.5) * RcpFrameDim;
	const uint eyeIndex = Stereo::GetEyeIndexFromTexCoord(uv);
	const float blendWeight = GetCenterFullMaskWeight(uv, eyeIndex);

	const half baseAo = srcBaseAo[pxCoord];

	// Periphery path: no center contribution, so avoid center texture reads.
	if (blendWeight <= 0.0) {
		outAo[pxCoord] = baseAo;
		return;
	}

	const half centerAo = srcCenterAo[pxCoord];
	const bool fullCenter = (blendWeight >= 1.0);

	if (fullCenter) {
		outAo[pxCoord] = centerAo;
	} else {
		outAo[pxCoord] = lerp(baseAo, centerAo, blendWeight);
	}
}
