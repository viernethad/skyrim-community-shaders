// Epochs inside DXVK's command stream. Ported from Community Shaders' RenderGraphRuntimeStream.cpp (branch rtgi-vulkan, GPL-3.0),
// reduced to the graphics queue: without compute and copy queues of the graph's own, no wait ever splits DXVK's command list.
#ifdef CSX_RENDER_GRAPH_ENABLED
#	include "RenderGraph/RenderGraphRuntimeInternal.h"

#	include "Globals.h"

namespace
{
	constexpr std::size_t kFramesBehind = 3;

	VkSemaphoreSubmitInfo At(VkSemaphore a_semaphore, std::uint64_t a_value)
	{
		return { VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO, nullptr, a_semaphore, a_value, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, 0 };
	}

	void NoCommands(void*, VkCommandBuffer) {}
}

bool RenderGraphRuntime::Impl::MakeStreamPoint(const DxvkOrgInteropDeviceInfo& a_info)
{
	const auto deviceProcAddr = reinterpret_cast<PFN_vkGetDeviceProcAddr>(a_info.getInstanceProcAddr(a_info.instance, "vkGetDeviceProcAddr"));
	if (!deviceProcAddr)
		return false;
	const auto createSemaphore = reinterpret_cast<PFN_vkCreateSemaphore>(deviceProcAddr(a_info.device, "vkCreateSemaphore"));
	destroySemaphore = reinterpret_cast<PFN_vkDestroySemaphore>(deviceProcAddr(a_info.device, "vkDestroySemaphore"));
	waitSemaphores = reinterpret_cast<PFN_vkWaitSemaphores>(deviceProcAddr(a_info.device, "vkWaitSemaphores"));
	vkDevice = a_info.device;
	VkSemaphoreTypeCreateInfo type{ VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO };
	type.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE;
	VkSemaphoreCreateInfo create{ VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO };
	create.pNext = &type;
	return createSemaphore && destroySemaphore && waitSemaphores && createSemaphore(vkDevice, &create, nullptr, &streamPoint) == VK_SUCCESS;
}

bool RenderGraphRuntime::Impl::Append(std::vector<VkSemaphoreSubmitInfo>& a_to, const std::vector<rhi::TimelinePoint>& a_points) const
{
	for (const auto& point : a_points) {
		rhi::Timeline timeline(point.t);
		timeline.impl = nativeTimelines.Get().impl;
		timeline.vt = nativeTimelines.Get().vt;
		rhi::VulkanTimelineInfo info{};
		if (!rhi::QueryNativeTimeline(timeline, rhi::RHI_IID_VK_TIMELINE, &info, sizeof(info)))
			return false;
		a_to.push_back(At(static_cast<VkSemaphore>(info.timeline), point.value));
	}
	return true;
}

void RenderGraphRuntime::Impl::StartStream()
{
	std::vector<std::uint32_t> epochs;
	for (std::uint32_t segment = 0; segment < static_cast<std::uint32_t>(Segment::Count); ++segment)
		epochs.push_back(segment);
	host->SetExternalEpochs(epochs);
	host->SetAsyncEpochs(std::move(epochs));
}

void RenderGraphRuntime::Impl::FailStream(std::string_view a_what)
{
	logger::error("[ORG] An epoch in DXVK's command stream failed: {}", a_what);
	streamFailure.store(VK_ERROR_UNKNOWN, std::memory_order_release);
}

void RenderGraphRuntime::Impl::RecordStreamSegment(void* a_user, VkCommandBuffer a_commandBuffer)
{
	const std::unique_ptr<StreamSegment> segment(static_cast<StreamSegment*>(a_user));
	const auto commands = rhi::vulkan::AdoptCommandBuffer(segment->device, a_commandBuffer, rhi::QueueKind::Graphics);
	if (!commands)
		return segment->impl->FailStream("DXVK's command buffer could not be adopted");
	try {
		segment->execution->Execute(segment->index, commands.Get());
	} catch (const std::exception& error) {
		segment->impl->FailStream(error.what());
	}
}

void RenderGraphRuntime::Impl::RecordStreamEpoch(void* a_user, const DxvkOrgInteropStreamRecorder* a_recorder)
{
	const std::unique_ptr<StreamEpoch> epoch(static_cast<StreamEpoch*>(a_user));
	auto& self = *epoch->impl;
	if (epoch->execution && !epoch->execution->WaitFinished())
		self.FailStream("its tickets were not finished");
	const std::size_t segments = epoch->execution ? epoch->execution->segments.size() : 0;
	std::vector<VkSemaphoreSubmitInfo> waits, signals;
	// The epoch's point goes with its last segment, or alone.
	for (std::size_t index = 0; index < (std::max<std::size_t>)(segments, 1); ++index) {
		waits.clear();
		signals.clear();
		bool split = false;
		if (index < segments) {
			const auto& segment = epoch->execution->segments[index];
			split = segment.split && index;
			if (!self.Append(waits, segment.waits) || !self.Append(signals, segment.signals))
				self.FailStream("a segment's timeline is not a Vulkan one");
		}
		if (index + 1 >= segments)
			signals.push_back(At(self.streamPoint, epoch->point));

		DxvkOrgInteropExternalCommands commands{};
		commands.version = DXVK_ORG_EXTERNAL_COMMANDS_VERSION;
		commands.callback = &NoCommands;
		std::unique_ptr<StreamSegment> segment;
		if (index < segments) {
			segment = std::make_unique<StreamSegment>(StreamSegment{ &self, epoch->execution, index, epoch->device });
			commands.flags = DXVK_ORG_EXTERNAL_COMMANDS_BINDS_STATE | DXVK_ORG_EXTERNAL_COMMANDS_FULL_BARRIER;
			commands.callback = &RecordStreamSegment;
			commands.user = segment.get();
		}
		commands.waitCount = static_cast<std::uint32_t>(waits.size());
		commands.waits = waits.data();
		commands.signalCount = static_cast<std::uint32_t>(signals.size());
		commands.signals = signals.data();
		commands.label = "CS render graph";
		if (SUCCEEDED(a_recorder->record(a_recorder->context, &commands, split ? VK_TRUE : VK_FALSE)))
			(void)segment.release();  // the callback's
		else
			self.FailStream("DXVK rejected its commands");
	}
}

bool RenderGraphRuntime::Impl::EmitEpoch(std::shared_ptr<org::ExternalEpochExecution> a_execution)
{
	auto epoch = std::make_unique<StreamEpoch>(StreamEpoch{ this, std::move(a_execution), streamPointValue + 1, device->Get() });
	if (FAILED(DxvkExports::Get().emitDeferredExternalCommands(d3d11Device, &RecordStreamEpoch, epoch.get())))
		return false;
	(void)epoch.release();  // the callback's
	++streamPointValue;
	return true;
}

bool RenderGraphRuntime::Impl::WaitForStreamPoint(std::uint64_t a_value, std::chrono::milliseconds a_timeout) const
{
	VkSemaphoreWaitInfo wait{ VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO };
	wait.semaphoreCount = 1;
	wait.pSemaphores = &streamPoint;
	wait.pValues = &a_value;
	return waitSemaphores(vkDevice, &wait, std::chrono::nanoseconds(a_timeout).count()) == VK_SUCCESS;
}

void RenderGraphRuntime::Impl::PaceFrame()
{
	if (!EmitEpoch(nullptr))
		return FailStream("DXVK rejected a frame's end");
	frameEnds.push_back(streamPointValue);
	if (frameEnds.size() <= kFramesBehind)
		return;
	// The presents since then flushed it to the queue. Should one not have, the wait must not hang the game.
	if (!WaitForStreamPoint(frameEnds.front(), std::chrono::seconds(1)))
		logger::warn("[ORG] The GPU did not reach the end of an earlier frame within a second");
	frameEnds.pop_front();
}
#endif
