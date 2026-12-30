#pragma once

// volk must precede every Vulkan header in this translation unit.
#include <rhi_interop_vulkan.h>

#include "DxvkExports.h"
#include "RenderGraph/RenderGraphRuntime.h"

#include <OpenRenderGraph/GraphHost.h>
#include <OpenRenderGraph/Runtime.h>

#include <atomic>
#include <chrono>

struct RenderGraphRuntime::Impl
{
	ID3D11Device* d3d11Device = nullptr;
	std::unique_ptr<rhi::DevicePtr> device = std::make_unique<rhi::DevicePtr>();
	std::shared_ptr<org::Runtime> orgRuntime;
	std::unique_ptr<org::GraphHost> host;
	std::thread::id streamThread;
	std::atomic<std::uint64_t> streamEnqueued{ 0 };
	std::atomic<std::uint64_t> streamSubmitted{ 0 };
	std::atomic<VkResult> streamFailure{ VK_SUCCESS };

	static void LockQueue(void* a_user, VkQueue a_queue);
	static void UnlockQueue(void* a_user, VkQueue a_queue);
	/** @brief BasicRHI's submissions, put into DXVK's command stream after every D3D11 command so far. */
	static VkResult Submit(void* a_user, VkQueue a_queue, const VkSubmitInfo2& a_submit);
	static void OnStreamSubmitted(void* a_user, VkResult a_result);
	static void OnDxvkTeardown(void* a_user, VkDevice a_device);
	bool WaitForStreamSubmissions(std::chrono::milliseconds a_timeout);
};
