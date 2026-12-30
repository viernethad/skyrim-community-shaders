#include "Vulkan/DxvkInterop.h"

#ifdef CSX_VULKAN_ENABLED

namespace
{
	constexpr std::uint32_t kCommandBufferCount = 8;
}

MIDL_INTERFACE("5546cf8c-77e7-4341-b05d-8d4d5000e77d")
IDXGIVkInteropSurface : public IUnknown
{
	virtual HRESULT STDMETHODCALLTYPE GetDevice(IDXGIVkInteropDevice * *a_device) = 0;
	virtual HRESULT STDMETHODCALLTYPE GetVulkanImageInfo(VkImage * a_image, VkImageLayout * a_layout, VkImageCreateInfo * a_info) = 0;
};

MIDL_INTERFACE("e2ef5fa5-dc21-4af7-90c4-f67ef6a09323")
IDXGIVkInteropDevice : public IUnknown
{
	virtual void STDMETHODCALLTYPE GetVulkanHandles(VkInstance * a_instance, VkPhysicalDevice * a_physicalDevice, VkDevice * a_device) = 0;
	virtual void STDMETHODCALLTYPE GetSubmissionQueue(VkQueue * a_queue, std::uint32_t * a_queueFamily) = 0;
	virtual void STDMETHODCALLTYPE TransitionSurfaceLayout(IDXGIVkInteropSurface * a_surface, const VkImageSubresourceRange* a_range, VkImageLayout a_oldLayout, VkImageLayout a_newLayout) = 0;
	virtual void STDMETHODCALLTYPE FlushRenderingCommands() = 0;
	virtual void STDMETHODCALLTYPE LockSubmissionQueue() = 0;
	virtual void STDMETHODCALLTYPE ReleaseSubmissionQueue() = 0;
};

DxvkInterop& DxvkInterop::Get()
{
	static DxvkInterop singleton;
	return singleton;
}

bool DxvkInterop::Check(VkResult a_result, const char* a_operation)
{
	if (a_result == VK_SUCCESS)
		return true;
	// A lost device never recovers, and after other errors the state of the slots is unknown.
	available = false;
	logger::error("[Vulkan] {} failed ({}); the Vulkan interop stays off for this session.", a_operation, static_cast<int>(a_result));
	return false;
}

bool DxvkInterop::Initialize(ID3D11Device* a_device)
{
	std::scoped_lock lock(mutex);
	if (initialized || !a_device)
		return available;
	initialized = true;

	if (FAILED(a_device->QueryInterface(__uuidof(IDXGIVkInteropDevice), interop.put_void()))) {
		logger::info("[Vulkan] D3D11 does not run on DXVK; the Vulkan interop stays off.");
		return false;
	}
	interop->GetVulkanHandles(&instance, &physicalDevice, &device);
	interop->GetSubmissionQueue(&queue, &queueFamily);
	if (!instance || !physicalDevice || !device || !queue) {
		logger::error("[Vulkan] DXVK returned no Vulkan device.");
		return false;
	}

	available = ResolveFunctions() && CreateSlots();
	if (available)
		logger::info("[Vulkan] Using DXVK's Vulkan device, queue family {}.", queueFamily);
	return available;
}

bool DxvkInterop::ResolveFunctions()
{
	const HMODULE loader = ::GetModuleHandleW(L"vulkan-1.dll") ? ::GetModuleHandleW(L"vulkan-1.dll") : ::GetModuleHandleW(L"winevulkan.dll");
	const auto getInstanceProcAddr = loader ? reinterpret_cast<PFN_vkGetInstanceProcAddr>(
												  reinterpret_cast<void*>(::GetProcAddress(loader, "vkGetInstanceProcAddr"))) :
	                                          nullptr;
	const auto getDeviceProcAddr = getInstanceProcAddr ? reinterpret_cast<PFN_vkGetDeviceProcAddr>(
															 getInstanceProcAddr(instance, "vkGetDeviceProcAddr")) :
	                                                     nullptr;
	if (!getDeviceProcAddr) {
		logger::error("[Vulkan] The Vulkan loader is missing.");
		return false;
	}
	deviceProcAddr = getDeviceProcAddr;

	bool complete = true;
	const auto resolve = [&]<class Function>(Function& a_function, const char* a_name) {
		a_function = reinterpret_cast<Function>(getDeviceProcAddr(device, a_name));
		complete &= a_function != nullptr;
	};
	resolve(vk.vkCreateCommandPool, "vkCreateCommandPool");
	resolve(vk.vkAllocateCommandBuffers, "vkAllocateCommandBuffers");
	resolve(vk.vkBeginCommandBuffer, "vkBeginCommandBuffer");
	resolve(vk.vkEndCommandBuffer, "vkEndCommandBuffer");
	resolve(vk.vkCreateFence, "vkCreateFence");
	resolve(vk.vkGetFenceStatus, "vkGetFenceStatus");
	resolve(vk.vkResetFences, "vkResetFences");
	resolve(vk.vkQueueSubmit, "vkQueueSubmit");
	resolve(vk.vkCmdPipelineBarrier, "vkCmdPipelineBarrier");
	resolve(vk.vkCmdCopyImage, "vkCmdCopyImage");
	if (!complete)
		logger::error("[Vulkan] The device lacks a basic function.");
	return complete;
}

bool DxvkInterop::CreateSlots()
{
	VkCommandPoolCreateInfo poolInfo{ VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO };
	poolInfo.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
	poolInfo.queueFamilyIndex = queueFamily;
	if (!Check(vk.vkCreateCommandPool(device, &poolInfo, nullptr, &commandPool), "vkCreateCommandPool"))
		return false;

	std::vector<VkCommandBuffer> commandBuffers(kCommandBufferCount);
	VkCommandBufferAllocateInfo allocateInfo{ VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO };
	allocateInfo.commandPool = commandPool;
	allocateInfo.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
	allocateInfo.commandBufferCount = kCommandBufferCount;
	if (!Check(vk.vkAllocateCommandBuffers(device, &allocateInfo, commandBuffers.data()), "vkAllocateCommandBuffers"))
		return false;

	slots.resize(kCommandBufferCount);
	for (std::uint32_t slot = 0; slot < kCommandBufferCount; ++slot) {
		slots[slot].commands = commandBuffers[slot];
		VkFenceCreateInfo fenceInfo{ VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
		fenceInfo.flags = VK_FENCE_CREATE_SIGNALED_BIT;
		if (!Check(vk.vkCreateFence(device, &fenceInfo, nullptr, &slots[slot].finished), "vkCreateFence"))
			return false;
	}
	return true;
}

std::optional<DxvkInterop::Image> DxvkInterop::GetImage(ID3D11Resource* a_resource) const
{
	winrt::com_ptr<IDXGIVkInteropSurface> surface;
	if (!available || !a_resource || FAILED(a_resource->QueryInterface(__uuidof(IDXGIVkInteropSurface), surface.put_void())))
		return std::nullopt;
	Image image;
	if (FAILED(surface->GetVulkanImageInfo(&image.handle, &image.layout, &image.info)))
		return std::nullopt;
	return image;
}

/**
 * DXVK holds back D3D11 clears until D3D11 itself uses the texture, even across
 * FlushRenderingCommands. Vulkan would read the old content, and the clear would wipe its result.
 * Asking for a transition ends DXVK's pass and executes them; with equal layouts it does nothing else.
 */
void DxvkInterop::ExecuteHeldBackClears(ID3D11Resource* a_resource)
{
	winrt::com_ptr<IDXGIVkInteropSurface> surface;
	const auto image = GetImage(a_resource);
	if (!image || FAILED(a_resource->QueryInterface(__uuidof(IDXGIVkInteropSurface), surface.put_void())))
		return;
	const VkImageSubresourceRange everything{ VK_IMAGE_ASPECT_COLOR_BIT, 0, image->info.mipLevels, 0, image->info.arrayLayers };
	interop->TransitionSurfaceLayout(surface.get(), &everything, image->layout, image->layout);
}

DxvkInterop::Slot* DxvkInterop::FindFreeSlot()
{
	for (auto& slot : slots) {
		const VkResult status = vk.vkGetFenceStatus(device, slot.finished);
		if (status == VK_SUCCESS)
			return &slot;
		if (status != VK_NOT_READY && !Check(status, "vkGetFenceStatus"))
			return nullptr;
	}
	return nullptr;
}

bool DxvkInterop::Submit(const RecordCommands& a_record, std::span<ID3D11Resource* const> a_usedResources)
{
	std::scoped_lock lock(mutex);
	if (!available)
		return false;
	Slot* slot = FindFreeSlot();
	if (!slot)
		return false;

	slot->usedResources.clear();
	for (auto* resource : a_usedResources)
		slot->usedResources.emplace_back().copy_from(resource);

	VkCommandBufferBeginInfo beginInfo{ VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
	beginInfo.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
	if (!Check(vk.vkBeginCommandBuffer(slot->commands, &beginInfo), "vkBeginCommandBuffer"))
		return false;
	a_record(slot->commands, vk);
	if (!Check(vk.vkEndCommandBuffer(slot->commands), "vkEndCommandBuffer") ||
		!Check(vk.vkResetFences(device, 1, &slot->finished), "vkResetFences"))
		return false;

	VkSubmitInfo submitInfo{ VK_STRUCTURE_TYPE_SUBMIT_INFO };
	submitInfo.commandBufferCount = 1;
	submitInfo.pCommandBuffers = &slot->commands;
	for (auto* resource : a_usedResources)
		ExecuteHeldBackClears(resource);
	interop->FlushRenderingCommands();
	interop->LockSubmissionQueue();
	const VkResult result = vk.vkQueueSubmit(queue, 1, &submitInfo, slot->finished);
	interop->ReleaseSubmissionQueue();
	return Check(result, "vkQueueSubmit");
}

#endif
