#ifdef CSX_RENDER_GRAPH_ENABLED
// volk must precede every Vulkan header in this translation unit.
#	include <rhi_interop_vulkan.h>

#	include "RenderGraph/DxgiFormats.h"
#	include "RenderGraph/DxvkImageImport.h"
#	include "RenderGraph/RenderGraphRuntime.h"

#	include <Resources/ExternalTextureResource.h>
#	include <Resources/TextureDescription.h>
#	include <rhi_helpers.h>

namespace RenderGraph
{
	std::optional<rhi::ResourceLayout> HomeLayoutOf(VkImageLayout a_layout)
	{
		switch (a_layout) {
		case VK_IMAGE_LAYOUT_GENERAL:
			return rhi::ResourceLayout::Common;
		case VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL:
			return rhi::ResourceLayout::ShaderResource;
		case VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL:
			return rhi::ResourceLayout::RenderTarget;
		case VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL:
			return rhi::ResourceLayout::DepthReadWrite;
		case VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL:
			return rhi::ResourceLayout::DepthRead;
		default:
			return std::nullopt;
		}
	}

	rhi::ResourcePtr ImportDxvkImage(rhi::Device a_device, const DxvkOrgInteropImageInfo& a_image, const char* a_name)
	{
		if (!HomeLayoutOf(a_image.layout))
			return {};
		rhi::vulkan::ImportedImageDesc import{};
		import.image = a_image.image;
		import.createInfo.flags = a_image.flags;
		import.createInfo.imageType = a_image.type;
		import.createInfo.format = a_image.format;
		import.createInfo.extent = a_image.extent;
		import.createInfo.mipLevels = a_image.mipLevels;
		import.createInfo.arrayLayers = a_image.arrayLayers;
		import.createInfo.samples = a_image.samples;
		import.createInfo.tiling = VK_IMAGE_TILING_OPTIMAL;
		import.createInfo.usage = a_image.usage;
		import.createInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
		import.createInfo.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
		import.currentLayout = a_image.layout;
		// In GENERAL, DXVK and the graph share the image with memory barriers alone.
		// In any other layout the graph moves it between layouts and returns it to this one.
		import.simultaneousAccess = a_image.layout == VK_IMAGE_LAYOUT_GENERAL;
		import.debugName = a_name;
		rhi::ResourcePtr resource;
		if (rhi::vulkan::import_image(a_device, import, resource) != rhi::Result::Ok)
			return {};
		return resource;
	}

	std::shared_ptr<org::ExternalTextureResource> ImportDxvkTexture(rhi::Device a_device, const DxvkOrgInteropImageInfo& a_image,
		org::TextureDescription a_desc, const char* a_name)
	{
		const auto home = HomeLayoutOf(a_image.layout);
		auto resource = ImportDxvkImage(a_device, a_image, a_name);
		if (!home || !resource)
			return nullptr;
		// The graph finds the image in its home state and gives it back in it.
		a_desc.initialLayout = *home;
		auto result = org::ExternalTextureResource::CreateShared(std::move(resource), a_desc, *home == rhi::ResourceLayout::Common);
		if (result)
			result->SetName(a_name);
		return result;
	}

	static std::shared_ptr<org::ExternalTextureResource> ImportTexture2D(ID3D11Texture2D* a_texture, rhi::Format a_format, std::uint16_t a_channels,
		bool a_unorderedAccess, bool a_cubeFaces, const char* a_name)
	{
		auto& runtime = RenderGraphRuntime::Get();
		DxvkOrgInteropResourceInfo info{};
		if (!a_texture || a_format == rhi::Format::Unknown || !runtime.DescribeResource(a_texture, info))
			return nullptr;
		D3D11_TEXTURE2D_DESC textureDesc{};
		a_texture->GetDesc(&textureDesc);
		const auto& image = info.image;
		org::TextureDescription desc{};
		for (std::uint32_t mip = 0; mip < (std::max)(image.mipLevels, 1u); ++mip)
			desc.imageDimensions.push_back({ (std::max)(image.extent.width >> mip, 1u), (std::max)(image.extent.height >> mip, 1u) });
		const std::uint32_t layers = (std::max)(image.arrayLayers, 1u);
		// A cube's shader resource view is a cube view, and arraySize counts cubes.
		desc.isCubemap = !a_cubeFaces && (textureDesc.MiscFlags & D3D11_RESOURCE_MISC_TEXTURECUBE) != 0 && layers % 6 == 0;
		desc.arraySize = desc.isCubemap ? layers / 6 : layers;
		desc.isArray = desc.arraySize > 1;
		desc.channels = a_channels;
		desc.format = a_format;
		desc.hasSRV = true;
		desc.hasUAV = a_unorderedAccess;
		return ImportDxvkTexture(runtime.Device(), image, desc, a_name);
	}

	std::shared_ptr<org::ExternalTextureResource> ImportD3D11Texture(ID3D11Texture2D* a_texture, rhi::Format a_format, std::uint16_t a_channels,
		bool a_unorderedAccess, const char* a_name)
	{
		return ImportTexture2D(a_texture, a_format, a_channels, a_unorderedAccess, false, a_name);
	}

	std::shared_ptr<org::ExternalTextureResource> ImportD3D11CubeFaces(ID3D11Texture2D* a_texture, rhi::Format a_format, std::uint16_t a_channels,
		bool a_unorderedAccess, const char* a_name)
	{
		return ImportTexture2D(a_texture, a_format, a_channels, a_unorderedAccess, true, a_name);
	}

	std::shared_ptr<org::ExternalTextureResource> ImportD3D11Volume(ID3D11Texture3D* a_texture, rhi::Format a_format, std::uint16_t a_channels,
		bool a_unorderedAccess, const char* a_name)
	{
		auto& runtime = RenderGraphRuntime::Get();
		DxvkOrgInteropResourceInfo info{};
		if (!a_texture || a_format == rhi::Format::Unknown || !runtime.DescribeResource(a_texture, info))
			return nullptr;
		D3D11_TEXTURE3D_DESC textureDesc{};
		a_texture->GetDesc(&textureDesc);
		if (textureDesc.MipLevels != 1)
			return nullptr;
		org::TextureDescription desc{};
		desc.type = rhi::ResourceType::Texture3D;
		desc.imageDimensions.push_back({ textureDesc.Width, textureDesc.Height });
		desc.depth = textureDesc.Depth;
		desc.channels = a_channels;
		desc.format = a_format;
		desc.hasSRV = true;
		desc.hasUAV = a_unorderedAccess;
		return ImportDxvkTexture(runtime.Device(), info.image, desc, a_name);
	}

	std::shared_ptr<org::ExternalTextureResource> ImportD3D11Depth(ID3D11Texture2D* a_texture, const char* a_name)
	{
		auto& runtime = RenderGraphRuntime::Get();
		DxvkOrgInteropResourceInfo info{};
		if (!a_texture || !runtime.DescribeResource(a_texture, info))
			return nullptr;
		D3D11_TEXTURE2D_DESC textureDesc{};
		a_texture->GetDesc(&textureDesc);
		const auto formats = DxgiFormats::DepthFormatsOf(textureDesc.Format);
		if (formats.dsv == DXGI_FORMAT_UNKNOWN || textureDesc.MipLevels != 1 || textureDesc.SampleDesc.Count != 1)
			return nullptr;
		org::TextureDescription desc{};
		desc.imageDimensions.push_back({ textureDesc.Width, textureDesc.Height });
		desc.channels = 1;
		desc.arraySize = textureDesc.ArraySize;
		desc.isArray = desc.arraySize > 1;
		// CS's DescribeDepth: the image has the depth format, and its shader resource view the format that reads the depth.
		desc.format = rhi::helpers::ToRHI(formats.dsv);
		desc.hasDSV = true;
		desc.dsvFormat = desc.format;
		desc.hasSRV = true;
		desc.srvFormat = rhi::helpers::ToRHI(formats.srv);
		return ImportDxvkTexture(runtime.Device(), info.image, desc, a_name);
	}
}
#endif
