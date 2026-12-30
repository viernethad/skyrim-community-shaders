#pragma once

#ifdef CSX_VULKAN_ENABLED

#	ifndef VK_NO_PROTOTYPES
#		define VK_NO_PROTOTYPES
#	endif
#	include <vulkan/vulkan_core.h>

#	include <d3d11.h>

#	include <cstdint>
#	include <functional>
#	include <mutex>
#	include <optional>
#	include <span>
#	include <vector>

#	include <winrt/base.h>

struct IDXGIVkInteropDevice;

/** The Vulkan functions used here, resolved from the device so that vulkan-1.dll stays optional. */
struct VulkanDeviceFunctions
{
	PFN_vkCreateCommandPool vkCreateCommandPool = nullptr;
	PFN_vkAllocateCommandBuffers vkAllocateCommandBuffers = nullptr;
	PFN_vkBeginCommandBuffer vkBeginCommandBuffer = nullptr;
	PFN_vkEndCommandBuffer vkEndCommandBuffer = nullptr;
	PFN_vkCreateFence vkCreateFence = nullptr;
	PFN_vkGetFenceStatus vkGetFenceStatus = nullptr;
	PFN_vkResetFences vkResetFences = nullptr;
	PFN_vkQueueSubmit vkQueueSubmit = nullptr;
	PFN_vkCmdPipelineBarrier vkCmdPipelineBarrier = nullptr;
	PFN_vkCmdCopyImage vkCmdCopyImage = nullptr;
};

/**
 * Records Vulkan commands on the device that DXVK uses for the game's D3D11 calls.
 *
 * Works with the bundled DXVK and with the one Proton brings. With any other D3D11 it reports
 * that it is unavailable, and callers keep their D3D11 path.
 *
 * Ported from DXVKInterop in Community Shaders by the Community Shaders team (branch
 * codex/vulkan-clean, GPL-3.0). Its presenter, HDR and frame generation parts are left out: VR
 * presents through OpenVR. The interop interfaces are DXVK's, by Philip Rebohle and contributors
 * (zlib licence).
 */
class DxvkInterop
{
public:
	/** A D3D11 texture as Vulkan sees it. DXVK expects it back in the same layout. */
	struct Image
	{
		VkImage handle = VK_NULL_HANDLE;
		VkImageLayout layout = VK_IMAGE_LAYOUT_UNDEFINED;
		VkImageCreateInfo info{ VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO };
	};

	using RecordCommands = std::function<void(VkCommandBuffer, const VulkanDeviceFunctions&)>;

	static DxvkInterop& Get();

	/** Finds the Vulkan device behind a_device. Asks only once; later calls return the first answer. */
	bool Initialize(ID3D11Device* a_device);

	bool IsAvailable() const noexcept { return available; }

	/** For libraries that create their own Vulkan objects. Valid once IsAvailable() is true. */
	VkDevice GetDevice() const noexcept { return device; }
	VkPhysicalDevice GetPhysicalDevice() const noexcept { return physicalDevice; }
	PFN_vkGetDeviceProcAddr GetDeviceProcAddr() const noexcept { return deviceProcAddr; }

	std::optional<Image> GetImage(ID3D11Resource* a_resource) const;

	/**
	 * Submits the commands behind all D3D11 work issued so far and before anything issued later.
	 * a_usedResources must name every D3D11 texture the commands touch.
	 *
	 * Call it on the render thread. They stay referenced until the card is done. Returns
	 * false without blocking if every command buffer is still busy, or after a Vulkan error, which
	 * ends the interop for this session.
	 */
	bool Submit(const RecordCommands& a_record, std::span<ID3D11Resource* const> a_usedResources);

private:
	struct Slot
	{
		VkCommandBuffer commands = VK_NULL_HANDLE;
		VkFence finished = VK_NULL_HANDLE;
		std::vector<winrt::com_ptr<ID3D11Resource>> usedResources;
	};

	bool ResolveFunctions();
	bool CreateSlots();
	void ExecuteHeldBackClears(ID3D11Resource* a_resource);
	Slot* FindFreeSlot();
	bool Check(VkResult a_result, const char* a_operation);

	std::mutex mutex;
	bool initialized = false;
	bool available = false;
	winrt::com_ptr<IDXGIVkInteropDevice> interop;
	VkInstance instance = VK_NULL_HANDLE;
	VkPhysicalDevice physicalDevice = VK_NULL_HANDLE;
	VkDevice device = VK_NULL_HANDLE;
	PFN_vkGetDeviceProcAddr deviceProcAddr = nullptr;
	VkQueue queue = VK_NULL_HANDLE;
	std::uint32_t queueFamily = 0;
	VkCommandPool commandPool = VK_NULL_HANDLE;
	VulkanDeviceFunctions vk;
	std::vector<Slot> slots;
};

#endif
