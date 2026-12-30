#pragma once

// Imports DXVK's images into BasicRHI and the render graph in the layout DXVK rests them in.
// An image resting in GENERAL is shared with simultaneous access. Any other is used exclusively, and the graph's
// home states give it back in that layout after each execution.
//
// Ported from Community Shaders (branch rtgi-vulkan, GPL-3.0) without its native mode, buffer imports and access check.

#include "RenderGraph/DxvkOrgInterop.h"

#include <d3d11.h>
#include <memory>
#include <optional>

#include <rhi.h>

namespace org
{
	class ExternalTextureResource;
	struct TextureDescription;
}

namespace RenderGraph
{
	/** @brief The graph layout of a layout DXVK rests images in, or nothing for one the graph has no equivalent of. */
	std::optional<rhi::ResourceLayout> HomeLayoutOf(VkImageLayout a_layout);

	/** @brief Wraps a DXVK image for BasicRHI in its resting layout. Null when the layout has no equivalent or the import fails. */
	rhi::ResourcePtr ImportDxvkImage(rhi::Device a_device, const DxvkOrgInteropImageInfo& a_image, const char* a_name);

	/** @brief Imports a DXVK image as a graph texture whose home state is its resting layout. Sets a_desc.initialLayout.
	*  A texture resting in GENERAL is Common-only. */
	std::shared_ptr<org::ExternalTextureResource> ImportDxvkTexture(rhi::Device a_device, const DxvkOrgInteropImageInfo& a_image,
		org::TextureDescription a_desc, const char* a_name);

	/** @brief Imports a D3D11 texture with all its mips, a cube as a cube, with a shader resource view and, if asked, an unordered access view.
	*  Null when DXVK cannot describe it or a_format is unknown. Render thread, with the runtime active. */
	std::shared_ptr<org::ExternalTextureResource> ImportD3D11Texture(ID3D11Texture2D* a_texture, rhi::Format a_format, std::uint16_t a_channels,
		bool a_unorderedAccess, const char* a_name);

	/** @brief As ImportD3D11Texture, with a cube as an array of its faces: the graph has no array view of a cube's shader resource. */
	std::shared_ptr<org::ExternalTextureResource> ImportD3D11CubeFaces(ID3D11Texture2D* a_texture, rhi::Format a_format, std::uint16_t a_channels,
		bool a_unorderedAccess, const char* a_name);

	/** @brief As ImportD3D11Texture, for a volume with one mip. */
	std::shared_ptr<org::ExternalTextureResource> ImportD3D11Volume(ID3D11Texture3D* a_texture, rhi::Format a_format, std::uint16_t a_channels,
		bool a_unorderedAccess, const char* a_name);

	/** @brief Imports the texture behind a view of a depth buffer, with a shader resource view of its depth. An array is imported whole.
	*  Null as above, or when the texture is no typeless depth texture. */
	std::shared_ptr<org::ExternalTextureResource> ImportD3D11Depth(ID3D11Texture2D* a_texture, const char* a_name);
}
