#pragma once

// volk must precede every Vulkan header in this translation unit.
#include <rhi_interop_vulkan.h>

#include "DxvkExports.h"
#include "RenderGraph/RenderGraphRuntime.h"

#include <ORGModuleServices/ShaderCompiler.h>
#include <OpenRenderGraph/GraphHost.h>
#include <OpenRenderGraph/Runtime.h>
#include <Render/RenderGraph/ExternalEpochExecution.h>

#include <atomic>
#include <chrono>
#include <deque>

struct RenderGraphRuntime::Impl
{
	ID3D11Device* d3d11Device = nullptr;
	std::shared_ptr<rhi::DevicePtr> device = std::make_shared<rhi::DevicePtr>();
	std::shared_ptr<org::Runtime> orgRuntime;
	std::unique_ptr<org::GraphHost> host;
	std::unique_ptr<org::services::ShaderCompiler> shaderCompiler;
	std::atomic<std::uint64_t> retiredSubmissions{ 0 };
	/** @brief ReleaseAfterGpu's owners, with the last submission that may use them. */
	std::vector<std::pair<std::uint64_t, std::shared_ptr<const void>>> releases;
	std::vector<std::function<void()>> shutdownReleases;
	std::atomic<std::thread::id> streamThread;
	std::atomic<std::uint64_t> streamEnqueued{ 0 };
	std::atomic<std::uint64_t> streamSubmitted{ 0 };
	std::atomic<VkResult> streamFailure{ VK_SUCCESS };

	/**
	 * @brief Whether epochs run inside DXVK's own command list, CS's default. Otherwise each is a submission of its own behind a flush.
	 * CS_ORG_STREAM=0 asks for the latter.
	 */
	bool inStream = false;
	/** @brief Lends its device to timeline handles, which carry none, so that BasicRHI can name their semaphores. */
	rhi::TimelinePtr nativeTimelines;
	VkDevice vkDevice = VK_NULL_HANDLE;
	PFN_vkDestroySemaphore destroySemaphore = nullptr;
	PFN_vkWaitSemaphores waitSemaphores = nullptr;
	/** @brief Set in DXVK's teardown callback: the D3D11 context may be gone, and DXVK has flushed it. */
	bool deviceEnding = false;
	/** @brief A timeline that DXVK's stream signals with every epoch and every frame's end. */
	VkSemaphore streamPoint = VK_NULL_HANDLE;
	/** @brief Render thread: the last value put into the stream. */
	std::uint64_t streamPointValue = 0;
	/** @brief Render thread: the values at the ends of the last frames, oldest first. */
	std::deque<std::uint64_t> frameEnds;

	/** @brief What DXVK's worker thread records at an epoch's place in the stream. */
	struct StreamEpoch
	{
		Impl* impl = nullptr;
		/** @brief Null at a frame's end, which only signals. */
		std::shared_ptr<org::ExternalEpochExecution> execution;
		std::uint64_t point = 0;
		rhi::Device device;
	};
	struct StreamSegment
	{
		Impl* impl = nullptr;
		std::shared_ptr<org::ExternalEpochExecution> execution;
		std::size_t index = 0;
		rhi::Device device;
	};

	bool MakeStreamPoint(const DxvkOrgInteropDeviceInfo& a_info);
	/** @brief Prepares every epoch ahead on the host's thread, for the stream. After the host is made. */
	void StartStream();
	/** @brief Render thread: puts the execution, or only a signal, into the stream after every D3D11 command so far. */
	bool EmitEpoch(std::shared_ptr<org::ExternalEpochExecution> a_execution);
	/** @brief Render thread, at a frame's end: waits until the GPU is at most kGameFramesInFlight frames behind. */
	void PaceFrame();
	bool WaitForStreamPoint(std::uint64_t a_value, std::chrono::milliseconds a_timeout) const;
	bool Append(std::vector<VkSemaphoreSubmitInfo>& a_to, const std::vector<rhi::TimelinePoint>& a_points) const;
	void FailStream(std::string_view a_what);
	static void RecordStreamEpoch(void* a_user, const DxvkOrgInteropStreamRecorder* a_recorder);
	static void RecordStreamSegment(void* a_user, VkCommandBuffer a_commandBuffer);

	static void LockQueue(void* a_user, VkQueue a_queue);
	static void UnlockQueue(void* a_user, VkQueue a_queue);
	/** @brief BasicRHI's submissions, put into DXVK's command stream after every D3D11 command so far. */
	static VkResult Submit(void* a_user, VkQueue a_queue, const VkSubmitInfo2& a_submit);
	static void OnStreamSubmitted(void* a_user, VkResult a_result);
	static void OnDxvkTeardown(void* a_user, VkDevice a_device);
	bool WaitForStreamSubmissions(std::chrono::milliseconds a_timeout);
};
