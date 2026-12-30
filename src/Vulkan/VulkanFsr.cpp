#include "Vulkan/VulkanFsr.h"

#ifdef CSX_VULKAN_ENABLED

#	include <FidelityFX/api/include/vk/ffx_api_vk.h>

namespace
{
	// FidelityFX::PluginDir. Its header cannot be included here: AMD's Direct3D 12 and Vulkan headers define the same names.
	constexpr const wchar_t* kLibraryFolder = L"Data\\Shaders\\Upscaling\\FidelityFX";

	// Far more frames than DXVK and the driver ever hold back.
	constexpr std::uint64_t kFramesUntilUnused = 120;

	void LogAmdMessage(uint32_t a_type, const wchar_t* a_message)
	{
		const auto text = stl::utf16_to_utf8(a_message ? a_message : L"").value_or("");
		if (a_type == FFX_API_MESSAGE_TYPE_ERROR)
			logger::error("[Vulkan FSR] {}", text);
		else
			logger::warn("[Vulkan FSR] {}", text);
	}

	/** One texture during the submission: the layout DXVK expects back and the one AMD's library expects. */
	struct UsedImage
	{
		ID3D11Resource* resource = nullptr;
		DxvkInterop::Image image;
		bool written = false;

		VkImageLayout WorkingLayout() const { return written ? VK_IMAGE_LAYOUT_GENERAL : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL; }

		FfxApiResource Describe() const
		{
			auto info = image.info;
			// AMD's helper takes this flag for "is really sRGB"; DXVK also sets it for other reasons.
			info.flags &= ~VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT;
			return ffxApiGetResourceVK(reinterpret_cast<void*>(image.handle), ffxApiGetImageResourceDescriptionVK(image.handle, info, 0),
				written ? FFX_API_RESOURCE_STATE_UNORDERED_ACCESS : FFX_API_RESOURCE_STATE_COMPUTE_READ);
		}
	};

	/** The textures of one submission, each once, although both eyes may use the same one. */
	class ImageList
	{
	public:
		FfxApiResource Use(ID3D11Resource* a_resource, bool a_written)
		{
			auto known = std::ranges::find(images, a_resource, &UsedImage::resource);
			if (known == images.end()) {
				const auto image = DxvkInterop::Get().GetImage(a_resource);
				const VkImageUsageFlags needed = a_written ? VK_IMAGE_USAGE_STORAGE_BIT : VK_IMAGE_USAGE_SAMPLED_BIT;
				if (!image || !(image->info.usage & needed)) {
					isComplete = false;
					return {};
				}
				images.push_back({ a_resource, *image, a_written });
				known = std::prev(images.end());
			}
			isComplete &= known->written == a_written;
			return known->Describe();
		}

		/** False once a texture had no usable Vulkan image, or was asked for both reading and writing. */
		bool IsComplete() const { return isComplete; }
		std::span<const UsedImage> All() const { return images; }

		std::vector<ID3D11Resource*> Resources() const
		{
			std::vector<ID3D11Resource*> resources;
			for (const auto& used : images)
				resources.push_back(used.resource);
			return resources;
		}

	private:
		std::vector<UsedImage> images;
		bool isComplete = true;
	};

	/** For outputs that Vulkan cannot write: brings our own texture's contents to the caller's. */
	void CopyToCallers(std::span<const VulkanFsr::Eye> a_eyes, std::span<ID3D11Resource* const> a_outputs, ID3D11DeviceContext* a_context)
	{
		for (const auto& eye : a_eyes) {
			if (a_outputs[eye.index] == eye.output)
				continue;
			const D3D11_BOX area{ 0, 0, 0, eye.parameters.upscaleSize.width, eye.parameters.upscaleSize.height, 1 };
			a_context->CopySubresourceRegion(eye.output, 0, 0, 0, 0, a_outputs[eye.index], 0, &area);
		}
	}

	void ChangeLayouts(VkCommandBuffer a_commands, const VulkanDeviceFunctions& a_vk, std::span<const UsedImage> a_images, bool a_toWorkingLayout)
	{
		std::vector<VkImageMemoryBarrier> barriers;
		for (const auto& used : a_images) {
			auto& barrier = barriers.emplace_back(VkImageMemoryBarrier{ VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER });
			barrier.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
			barrier.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
			barrier.oldLayout = a_toWorkingLayout ? used.image.layout : used.WorkingLayout();
			barrier.newLayout = a_toWorkingLayout ? used.WorkingLayout() : used.image.layout;
			barrier.srcQueueFamilyIndex = barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
			barrier.image = used.image.handle;
			barrier.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, used.image.info.mipLevels, 0, used.image.info.arrayLayers };
		}
		a_vk.vkCmdPipelineBarrier(a_commands, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0,
			0, nullptr, 0, nullptr, static_cast<std::uint32_t>(barriers.size()), barriers.data());
	}
}

VulkanFsr& VulkanFsr::Get()
{
	static VulkanFsr singleton;
	return singleton;
}

bool VulkanFsr::IsRequested()
{
	static const bool requested = [] {
		char value[2]{};
		return ::GetEnvironmentVariableA("CSX_FSR_VULKAN", value, sizeof(value)) == 1 && value[0] == '1';
	}();
	return requested;
}

bool VulkanFsr::IsInUse()
{
	return IsRequested() && !Get().failed;
}

bool VulkanFsr::Fail(const char* a_reason, long long a_code)
{
	failed = true;
	logger::error("[Vulkan FSR] {} ({}); off for this session.", a_reason, a_code);
	return false;
}

bool VulkanFsr::LoadLibraries()
{
	if (loaded)
		return true;
	const auto path = std::filesystem::absolute(std::filesystem::path(kLibraryFolder)) / L"amd_fidelityfx_loader_vk.dll";
	const HMODULE library = ::LoadLibraryExW(path.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
	if (!library)
		return Fail("amd_fidelityfx_loader_vk.dll does not load", ::GetLastError());
	ffxLoadFunctions(&amd, library);
	if (!amd.CreateContext || !amd.DestroyContext || !amd.Query || !amd.Dispatch)
		return Fail("AMD's library lacks a function");
	return loaded = true;
}

std::uint64_t VulkanFsr::FindNewestFsr3()
{
	const auto& interop = DxvkInterop::Get();
	VkDeviceContext device{ interop.GetDevice(), interop.GetPhysicalDevice(), interop.GetDeviceProcAddr() };
	std::uint64_t count = 0;
	ffxQueryDescGetVersions query{};
	query.header.type = FFX_API_QUERY_DESC_TYPE_GET_VERSIONS;
	query.createDescType = FFX_API_CREATE_CONTEXT_DESC_TYPE_UPSCALE;
	query.device = &device;
	query.outputCount = &count;
	if (amd.Query(nullptr, &query.header) != FFX_API_RETURN_OK || !count)
		return 0;
	std::vector<std::uint64_t> ids(count);
	std::vector<const char*> names(count);
	query.versionIds = ids.data();
	query.versionNames = names.data();
	if (amd.Query(nullptr, &query.header) != FFX_API_RETURN_OK)
		return 0;
	std::size_t newest = count;
	for (std::size_t version = 0; version < count; ++version)
		if (names[version] && names[version][0] == '3' && (newest == count || std::strcmp(names[version], names[newest]) > 0))
			newest = version;
	return newest == count ? 0 : ids[newest];
}

bool VulkanFsr::CreateContexts(const Setup& a_setup)
{
	if (setup)
		retired.push_back({ std::exchange(contexts, {}), frame });
	setup.reset();

	ffxOverrideVersion version{};
	version.header.type = FFX_API_DESC_TYPE_OVERRIDE_VERSION;
	if (!a_setup.newestVersion && !(version.versionId = FindNewestFsr3()))
		return Fail("AMD's library offers no FSR 3");

	const auto& interop = DxvkInterop::Get();
	for (auto& context : contexts) {
		ffxCreateContextDescUpscaleVersion interfaceVersion{};
		interfaceVersion.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_UPSCALE_VERSION;
		interfaceVersion.header.pNext = version.versionId ? &version.header : nullptr;
		interfaceVersion.version = FFX_UPSCALER_VERSION;

		ffxCreateBackendVKDesc backend{};
		backend.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_BACKEND_VK;
		backend.header.pNext = &interfaceVersion.header;
		backend.deviceContext = { interop.GetDevice(), interop.GetPhysicalDevice(), interop.GetDeviceProcAddr() };

		ffxCreateContextDescUpscale upscaler{};
		upscaler.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_UPSCALE;
		upscaler.header.pNext = &backend.header;
		upscaler.flags = a_setup.flags;
		upscaler.maxRenderSize = { a_setup.render.width, a_setup.render.height };
		upscaler.maxUpscaleSize = { a_setup.display.width, a_setup.display.height };
		upscaler.fpMessage = LogAmdMessage;
		if (const auto result = amd.CreateContext(&context, &upscaler.header, nullptr); result != FFX_API_RETURN_OK)
			return Fail("creating an upscaler failed", result);
	}
	setup = a_setup;

	ffxQueryGetProviderVersion provider{};
	provider.header.type = FFX_API_QUERY_DESC_TYPE_GET_PROVIDER_VERSION;
	FfxApiEffectMemoryUsage usage{};
	ffxQueryDescUpscaleGetGPUMemoryUsage memory{};
	memory.header.type = FFX_API_QUERY_DESC_TYPE_UPSCALE_GPU_MEMORY_USAGE;
	memory.gpuMemoryUsageUpscaler = &usage;
	(void)amd.Query(&contexts[0], &provider.header);
	(void)amd.Query(&contexts[0], &memory.header);
	logger::info("[Vulkan FSR] Version {} for {}x{} per eye, {} MB per eye.", provider.versionName ? provider.versionName : "unknown",
		a_setup.display.width, a_setup.display.height, usage.totalUsageInBytes / (1024 * 1024));
	return true;
}

void VulkanFsr::DestroyRetired()
{
	std::erase_if(retired, [&](Retired& a_retired) {
		if (frame - a_retired.frame < kFramesUntilUnused)
			return false;
		for (auto& context : a_retired.contexts)
			if (context)
				(void)amd.DestroyContext(&context, nullptr);
		return true;
	});
}

/** The output itself if shaders may write to it, otherwise a texture of our own, copied afterwards. */
ID3D11Resource* VulkanFsr::GetWritableOutput(const Eye& a_eye, ID3D11Device* a_device)
{
	const auto image = DxvkInterop::Get().GetImage(a_eye.output);
	if (!image)
		return nullptr;
	if (image->info.usage & VK_IMAGE_USAGE_STORAGE_BIT)
		return a_eye.output;

	winrt::com_ptr<ID3D11Texture2D> output;
	if (FAILED(a_eye.output->QueryInterface(output.put())))
		return nullptr;
	D3D11_TEXTURE2D_DESC wanted{}, current{};
	output->GetDesc(&wanted);
	wanted.BindFlags = D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_SHADER_RESOURCE;
	wanted.MiscFlags = 0;
	auto& own = ownOutputs[a_eye.index];
	if (own)
		own->GetDesc(&current);
	if (!own || std::memcmp(&wanted, &current, sizeof(wanted)) != 0) {
		own = nullptr;
		if (FAILED(a_device->CreateTexture2D(&wanted, nullptr, own.put())))
			return nullptr;
	}
	return own.get();
}

bool VulkanFsr::Upscale(const Setup& a_setup, std::span<const Eye> a_eyes, bool a_mayCreateContexts, ID3D11Device* a_device, ID3D11DeviceContext* a_context)
{
	if (failed || a_eyes.empty())
		return false;
	auto& interop = DxvkInterop::Get();
	if (!interop.Initialize(a_device))
		return Fail("no Vulkan device behind D3D11");
	if (setup != a_setup && (!a_mayCreateContexts || !LoadLibraries() || !CreateContexts(a_setup))) {
		++notServed;
		return false;
	}
	++frame;
	DestroyRetired();

	ImageList images;
	std::vector<std::pair<std::uint32_t, ffxDispatchDescUpscale>> dispatches;
	std::array<ID3D11Resource*, kEyes> outputs{};
	for (const auto& eye : a_eyes) {
		outputs[eye.index] = GetWritableOutput(eye, a_device);
		auto& [index, dispatch] = dispatches.emplace_back(eye.index, eye.parameters);
		dispatch.header = { FFX_API_DISPATCH_DESC_TYPE_UPSCALE, nullptr };
		dispatch.color = images.Use(eye.color, false);
		dispatch.depth = images.Use(eye.depth, false);
		dispatch.motionVectors = images.Use(eye.motionVectors, false);
		dispatch.exposure = {};
		dispatch.reactive = images.Use(eye.reactiveMask, false);
		dispatch.transparencyAndComposition = images.Use(eye.transparencyMask, false);
		dispatch.output = images.Use(outputs[eye.index], true);
	}
	if (!images.IsComplete())
		return Fail("a texture cannot be used from Vulkan");

	ffxReturnCode_t result = FFX_API_RETURN_OK;
	const bool submitted = interop.Submit([&](VkCommandBuffer a_commands, const VulkanDeviceFunctions& a_vk) {
		ChangeLayouts(a_commands, a_vk, images.All(), true);
		for (auto& [index, dispatch] : dispatches) {
			dispatch.commandList = a_commands;
			if (result == FFX_API_RETURN_OK)
				result = amd.Dispatch(&contexts[index], &dispatch.header);
		}
		ChangeLayouts(a_commands, a_vk, images.All(), false);
	},
		images.Resources());
	if (result != FFX_API_RETURN_OK)
		return Fail("upscaling failed", result);
	if (!submitted) {
		++notServed;
		return interop.IsAvailable() ? false : Fail("the submission failed");
	}

	CopyToCallers(a_eyes, outputs, a_context);
	// Proves in the log that this path does the work, and not only started.
	if (++upscaled % 2000 == 0)
		logger::info("[Vulkan FSR] {} upscales done, {} calls not served.", upscaled, notServed);
	return true;
}

#endif
