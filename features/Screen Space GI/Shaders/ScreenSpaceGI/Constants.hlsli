// Screen Space GI's per-frame constants (ScreenSpaceGI::SSGICB in C++), as one field list for both paths of common.hlsli.
// No field may cross a 16-byte row, and there may be no gaps: the render graph reads the struct tightly packed.
#define SSGI_CONSTANT_FIELDS(M, A)             \
	A(float4x4, PrevInvViewMat, 2)             \
	M(float4, NDCToViewMul)                    \
	M(float4, NDCToViewAdd)                    \
	M(float2, TexDim)                          \
	M(float2, RcpTexDim)                       \
	M(float2, FrameDim)                        \
	M(float2, RcpFrameDim)                     \
	M(uint, AOOutputResolved)                  \
	M(uint, NumSlices)                         \
	M(uint, NumSteps)                          \
	M(float, MinScreenRadius)                  \
	M(float, AORadius)                         \
	M(float, GIRadius)                         \
	M(float, EffectRadius)                     \
	M(float, Thickness)                        \
	M(float2, DepthFadeRange)                  \
	M(float, DepthFadeScaleConst)              \
	M(float, GISaturation)                     \
	M(float, GIDistanceCompensation)           \
	M(float, GICompensationMaxDist)            \
	M(float, pad1)                             \
	M(float, AOPower)                          \
	M(float, GIStrength)                       \
	M(float, DepthDisocclusion)                \
	M(float, NormalDisocclusion)               \
	M(uint, MaxAccumFrames)                    \
	M(float, BlurRadius)                       \
	M(float, DistanceNormalisation)            \
	M(float, VRCullDistance)                   \
	M(float, CenterFullResMaskScale)           \
	M(float4, CenterFullResMaskOffsets)        \
	M(float, CenterFullResMaskHorizontalScale) \
	M(float, CenterFullResMaskFeather)         \
	M(float, CenterDispatchOffsetX)            \
	M(float, CenterDispatchOffsetY)            \
	M(float, CenterDispatchSizeX)              \
	M(float, CenterDispatchSizeY)              \
	M(float2, pad)
