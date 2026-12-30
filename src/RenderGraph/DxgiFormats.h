#pragma once

#include <dxgiformat.h>

/** @brief DXGI format helpers of the graph's texture code. Ported from Community Shaders (branch rtgi-vulkan, GPL-3.0), depth formats only. */
namespace RenderGraph::DxgiFormats
{
	/** @brief A depth texture's formats: the typeless image, its depth-stencil view, its depth SRV, and its stencil SRV (Unknown without stencil). */
	struct DepthFormats
	{
		DXGI_FORMAT image = DXGI_FORMAT_UNKNOWN;
		DXGI_FORMAT dsv = DXGI_FORMAT_UNKNOWN;
		DXGI_FORMAT srv = DXGI_FORMAT_UNKNOWN;
		DXGI_FORMAT stencilSrv = DXGI_FORMAT_UNKNOWN;
	};

	/** @brief The formats of a typeless depth image format (R16, R24G8, R32, R32G8X24). All Unknown for any other format. */
	constexpr DepthFormats DepthFormatsOf(DXGI_FORMAT a_typeless) noexcept
	{
		switch (a_typeless) {
		case DXGI_FORMAT_R16_TYPELESS:
			return { a_typeless, DXGI_FORMAT_D16_UNORM, DXGI_FORMAT_R16_UNORM, DXGI_FORMAT_UNKNOWN };
		case DXGI_FORMAT_R24G8_TYPELESS:
			return { a_typeless, DXGI_FORMAT_D24_UNORM_S8_UINT, DXGI_FORMAT_R24_UNORM_X8_TYPELESS, DXGI_FORMAT_X24_TYPELESS_G8_UINT };
		case DXGI_FORMAT_R32_TYPELESS:
			return { a_typeless, DXGI_FORMAT_D32_FLOAT, DXGI_FORMAT_R32_FLOAT, DXGI_FORMAT_UNKNOWN };
		case DXGI_FORMAT_R32G8X24_TYPELESS:
			return { a_typeless, DXGI_FORMAT_D32_FLOAT_S8X24_UINT, DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS, DXGI_FORMAT_X32_TYPELESS_G8X24_UINT };
		default:
			return {};
		}
	}
}
