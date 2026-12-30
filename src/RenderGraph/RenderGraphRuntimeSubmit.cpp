#ifdef CSX_RENDER_GRAPH_ENABLED
#	include "RenderGraph/RenderGraphRuntimeInternal.h"

void RenderGraphRuntime::Impl::LockQueue(void* a_user, VkQueue)
{
	DxvkExports::Get().lockQueueSubmissions(static_cast<Impl*>(a_user)->d3d11Device, TRUE);
}

void RenderGraphRuntime::Impl::UnlockQueue(void* a_user, VkQueue)
{
	DxvkExports::Get().lockQueueSubmissions(static_cast<Impl*>(a_user)->d3d11Device, FALSE);
}

void RenderGraphRuntime::Impl::OnStreamSubmitted(void* a_user, VkResult a_result)
{
	auto* self = static_cast<Impl*>(a_user);
	if (a_result != VK_SUCCESS)
		self->streamFailure.store(a_result, std::memory_order_release);
	self->streamSubmitted.fetch_add(1, std::memory_order_release);
}

bool RenderGraphRuntime::Impl::WaitForStreamSubmissions(std::chrono::milliseconds a_timeout)
{
	const auto deadline = std::chrono::steady_clock::now() + a_timeout;
	const auto target = streamEnqueued.load(std::memory_order_acquire);
	while (streamSubmitted.load(std::memory_order_acquire) < target) {
		if (std::chrono::steady_clock::now() >= deadline)
			return false;
		std::this_thread::sleep_for(std::chrono::microseconds(200));
	}
	return true;
}

VkResult RenderGraphRuntime::Impl::Submit(void* a_user, VkQueue, const VkSubmitInfo2& a_submit)
{
	auto* self = static_cast<Impl*>(a_user);
	// From another thread the work would either jump ahead of the D3D11 commands or wait for them.
	if (std::this_thread::get_id() != self->streamThread.load(std::memory_order_relaxed)) {
		logger::error("[ORG] A graphics-queue submission came from another thread than the render thread");
		return VK_ERROR_UNKNOWN;
	}
	DxvkOrgInteropSubmission submission{};
	submission.version = DXVK_ORG_INTEROP_VERSION;
	submission.waitCount = a_submit.waitSemaphoreInfoCount;
	submission.waits = a_submit.pWaitSemaphoreInfos;
	submission.commandBufferCount = a_submit.commandBufferInfoCount;
	submission.commandBuffers = a_submit.pCommandBufferInfos;
	submission.signalCount = a_submit.signalSemaphoreInfoCount;
	submission.signals = a_submit.pSignalSemaphoreInfos;
	submission.onSubmitted = &Impl::OnStreamSubmitted;
	submission.user = self;
	submission.label = "CS render graph";
	self->streamEnqueued.fetch_add(1, std::memory_order_acq_rel);
	if (FAILED(DxvkExports::Get().enqueueInteropSubmission(self->d3d11Device, &submission))) {
		self->streamEnqueued.fetch_sub(1, std::memory_order_acq_rel);
		return VK_ERROR_UNKNOWN;
	}
	return VK_SUCCESS;
}
#endif
