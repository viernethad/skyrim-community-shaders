#ifdef CSX_RENDER_GRAPH_ENABLED
#	include "RenderGraph/RenderGraphRuntimeInternal.h"

#	include "Globals.h"
#	include "RenderGraph/Async/Lanes.h"
#	include "RenderGraph/ProgramService.h"
#	include "RenderGraph/SharedConstants.h"

#	include <Render/Runtime/IUploadService.h>
#	include <Render/Runtime/OpenRenderGraphSettings.h>
#	include <rhi_feature_info.h>

namespace
{
	constexpr std::uint32_t kGameFramesInFlight = 3;
	constexpr std::uint32_t kRunCapacity = 256;

	// Features BasicRHI needs beyond DXVK's own. The graph uses descriptor buffers, since VK_EXT_descriptor_heap rendered DLSS black on NVIDIA,
	// or update-after-bind descriptor sets on devices without mutable descriptors (Pascal). A device grants what it supports, and BasicRHI
	// adopts the model whose features it finds enabled.
	// vulkanMemoryModelDeviceScope is needed because DXVK enables vulkanMemoryModel, which makes DXC's device-scope atomics invalid without it.
	constexpr DxvkOrgInteropFeature kRequestedFeatures[] = {
		{ VK_EXT_DESCRIPTOR_BUFFER_EXTENSION_NAME, "descriptorBuffer" },
		{ VK_EXT_MUTABLE_DESCRIPTOR_TYPE_EXTENSION_NAME, "mutableDescriptorType" },
		// The descriptor-buffer model's heap sets are variable-count bindings (a bound heap need only cover its own capacity).
		{ nullptr, "descriptorBindingVariableDescriptorCount" },
		// The descriptor-sets model: one update-after-bind binding per descriptor kind, indexed non-uniformly.
		{ nullptr, "descriptorBindingStorageImageUpdateAfterBind" },
		{ nullptr, "descriptorBindingStorageBufferUpdateAfterBind" },
		{ nullptr, "descriptorBindingUniformTexelBufferUpdateAfterBind" },
		{ nullptr, "descriptorBindingStorageTexelBufferUpdateAfterBind" },
		{ nullptr, "shaderSampledImageArrayNonUniformIndexing" },
		{ nullptr, "shaderStorageImageArrayNonUniformIndexing" },
		{ nullptr, "shaderStorageBufferArrayNonUniformIndexing" },
		{ nullptr, "shaderUniformTexelBufferArrayNonUniformIndexing" },
		{ nullptr, "shaderStorageTexelBufferArrayNonUniformIndexing" },
		{ nullptr, "vulkanMemoryModelDeviceScope" },
		// FidelityFX's Vulkan backend barriers a depth-stencil image with the depth aspect alone. That is valid only with
		// separateDepthStencilLayouts, and AMD backs the game's D24S8 depth with D32_SFLOAT_S8_UINT (VUID-VkImageMemoryBarrier-image-03320).
		{ nullptr, "separateDepthStencilLayouts" },
		{ VK_EXT_DEVICE_GENERATED_COMMANDS_EXTENSION_NAME, "deviceGeneratedCommands" },
		// Per-pipeline robustness. BasicRHI drops DXVK's robustness2 bounds checks on the graph's pipelines
		// (BASICRHI_VK_PIPELINE_ROBUSTNESS). Optional: without it the graph keeps the device's robustness.
		{ VK_EXT_PIPELINE_ROBUSTNESS_EXTENSION_NAME, "pipelineRobustness" },
	};

	// What DXVK takes from the device's descriptor budgets, for BasicRHI's limit checks.
	// DXVK keeps up to DxvkSamplerPool::MaxSamplerCount samplers alive, with a descriptor each.
	constexpr uint32_t kDxvkSamplerPoolSize = 2048;
	// DxvkResourceDescriptorHeap::addRanges uses 8 MiB per resource descriptor buffer on 64-bit. One buffer is the steady state.
	constexpr VkDeviceSize kDxvkResourceDescriptorBufferBytes = 8ull << 20;

	// DXVK's sampler descriptor buffer size. Estimated from samplerDescriptorSize, since the exact size needs a device.
	// 0 when the device lacks VK_EXT_descriptor_buffer.
	VkDeviceSize DxvkSamplerDescriptorBufferBytes(PFN_vkGetInstanceProcAddr a_getInstanceProcAddr, VkInstance a_instance,
		VkPhysicalDevice a_physicalDevice)
	{
		const auto enumerate = reinterpret_cast<PFN_vkEnumerateDeviceExtensionProperties>(
			a_getInstanceProcAddr(a_instance, "vkEnumerateDeviceExtensionProperties"));
		const auto getProperties2 = reinterpret_cast<PFN_vkGetPhysicalDeviceProperties2>(
			a_getInstanceProcAddr(a_instance, "vkGetPhysicalDeviceProperties2"));
		if (!enumerate || !getProperties2)
			return 0;
		uint32_t count = 0;
		if (enumerate(a_physicalDevice, nullptr, &count, nullptr) != VK_SUCCESS)
			return 0;
		std::vector<VkExtensionProperties> extensions(count);
		if (enumerate(a_physicalDevice, nullptr, &count, extensions.data()) != VK_SUCCESS)
			return 0;
		// A structure of an extension the device lacks must not be chained into the query.
		const bool supported = std::any_of(extensions.begin(), extensions.begin() + count, [](const VkExtensionProperties& a_ext) {
			return std::strcmp(a_ext.extensionName, VK_EXT_DESCRIPTOR_BUFFER_EXTENSION_NAME) == 0;
		});
		if (!supported)
			return 0;
		VkPhysicalDeviceDescriptorBufferPropertiesEXT descriptorBuffer{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DESCRIPTOR_BUFFER_PROPERTIES_EXT };
		VkPhysicalDeviceProperties2 properties{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2 };
		properties.pNext = &descriptorBuffer;
		getProperties2(a_physicalDevice, &properties);
		const VkDeviceSize bytes = VkDeviceSize(kDxvkSamplerPoolSize) * descriptorBuffer.samplerDescriptorSize;
		const VkDeviceSize alignment = std::max<VkDeviceSize>(descriptorBuffer.descriptorBufferOffsetAlignment, 1);
		return (bytes + alignment - 1) / alignment * alignment;
	}

	// The binding requirements BasicRHI checks the device with. Negotiation and adoption must use the same ones.
	rhi::vulkan::BindingRequirements GraphBindingRequirements(PFN_vkGetInstanceProcAddr a_getInstanceProcAddr, VkInstance a_instance,
		VkPhysicalDevice a_physicalDevice)
	{
		rhi::vulkan::BindingRequirements requirements{};
		requirements.heapCapacities = rhi::DescriptorHeapCapacities{};
		// DXVK's sampler pool shares maxSamplerAllocationCount with the samplers BasicRHI creates on the descriptor-buffer model.
		requirements.hostSamplerObjects = kDxvkSamplerPoolSize;
		requirements.hostResourceDescriptorBufferBytes = kDxvkResourceDescriptorBufferBytes;
		requirements.hostSamplerDescriptorBufferBytes = DxvkSamplerDescriptorBufferBytes(a_getInstanceProcAddr, a_instance, a_physicalDevice);
		return requirements;
	}

	// Called inside DXVK's device creation, before the VkDevice exists. Must not call into D3D11 or DXVK, nor throw.
	uint32_t NegotiateBindingModel(void*, VkInstance a_instance, VkPhysicalDevice a_physicalDevice,
		PFN_vkGetInstanceProcAddr a_getInstanceProcAddr, uint32_t a_dxvkPreferredModel) noexcept
	{
		try {
			const rhi::vulkan::BindingRequirements requirements = GraphBindingRequirements(a_getInstanceProcAddr, a_instance, a_physicalDevice);
			const auto report = rhi::vulkan::EvaluateBindingModels(a_getInstanceProcAddr, a_instance, a_physicalDevice, requirements);
			const auto modelNames = [](uint32_t a_mask) {
				std::string names;
				if (a_mask & rhi::vulkan::BindingModel_DescriptorHeap)
					names += "descriptor heap";
				if (a_mask & rhi::vulkan::BindingModel_DescriptorBuffer)
					names += names.empty() ? "descriptor buffer" : ", descriptor buffer";
				if (a_mask & rhi::vulkan::BindingModel_DescriptorSets)
					names += names.empty() ? "descriptor sets" : ", descriptor sets";
				return names.empty() ? std::string("none") : names;
			};
			logger::info("[ORG] Binding model negotiation: DXVK prefers {}, BasicRHI supports {}",
				a_dxvkPreferredModel ? modelNames(a_dxvkPreferredModel) : std::string("legacy descriptor sets"), modelNames(report.supportedModels));
			for (const auto& check : report.checks)
				logger::info("[ORG]   {}", check);
			logger::info("[ORG] Shader-visible heap capacities: descriptor heap {} / {}, descriptor buffer {} / {}, descriptor sets {} / {} (CBV/SRV/UAV / "
						 "sampler; 0: unsupported)",
				report.heapModelResources, report.heapModelSamplers, report.bufferModelResources, report.bufferModelSamplers, report.setsModelResources,
				report.setsModelSamplers);
			// Descriptor buffers, or sets of the graph's own beside DXVK's legacy sets (kRequestedFeatures).
			return report.supportedModels & (rhi::vulkan::BindingModel_DescriptorBuffer | rhi::vulkan::BindingModel_DescriptorSets);
		} catch (...) {
			return 0;
		}
	}

	// A feature struct in the chain the device was created with (DxvkOrgInteropDeviceInfo::enabledFeatures), or null.
	template <class T>
	const T* FindFeatures(const VkPhysicalDeviceFeatures2* a_chain, VkStructureType a_type)
	{
		for (auto* s = a_chain ? static_cast<const VkBaseInStructure*>(a_chain->pNext) : nullptr; s; s = s->pNext)
			if (s->sType == a_type)
				return reinterpret_cast<const T*>(s);
		return nullptr;
	}

	bool HasExtension(const DxvkOrgInteropDeviceInfo& a_info, const char* a_name)
	{
		const std::span extensions(a_info.enabledExtensions, a_info.enabledExtensionCount);
		return std::ranges::any_of(extensions, [&](const char* a_extension) { return a_extension && std::strcmp(a_extension, a_name) == 0; });
	}
}

RenderGraphRuntime::RenderGraphRuntime() = default;
RenderGraphRuntime::~RenderGraphRuntime() = default;

RenderGraphRuntime& RenderGraphRuntime::Get()
{
	// Never destroyed: DXVK's device, which the graph's objects belong to, may be gone at process exit.
	static auto* runtime = new RenderGraphRuntime();
	return *runtime;
}

bool RenderGraphRuntime::Requested()
{
	static const bool requested = [] {
		wchar_t value[2]{};
		return ::GetEnvironmentVariableW(L"CS_ORG", value, 2) == 1 && value[0] == L'1';
	}();
	return requested;
}

bool RenderGraphRuntime::IsActive() const { return impl != nullptr; }
const std::string& RenderGraphRuntime::GetDisabledReason() const { return disabledReason; }
org::GraphHost* RenderGraphRuntime::Host() { return impl ? impl->host.get() : nullptr; }
rhi::Device RenderGraphRuntime::Device() { return impl ? impl->device->Get() : rhi::Device{}; }

void RenderGraphRuntime::RequestDeviceFeatures()
{
	if (!Requested())
		return;
	const auto& dxvk = DxvkExports::Get();
	// Initialize names what an older DXVK lacks.
	if (!dxvk.requestDeviceFeatures || !dxvk.setBindingModelCallback)
		return;
	const DxvkOrgInteropFeatureRequest desc{ DXVK_ORG_INTEROP_VERSION, static_cast<uint32_t>(std::size(kRequestedFeatures)), kRequestedFeatures };
	if (FAILED(dxvk.requestDeviceFeatures(&desc)))
		logger::warn("[ORG] DXVK rejected the render graph device feature request");
	// Push descriptors: on the descriptor-sets model BasicRHI binds constant buffers as uniform buffers in a push descriptor set
	// (bound uniform buffers). Without them those are heap storage buffers, which nearly doubled DCLF's main pass on Maxwell.
	// DXVK has no table entry for the extension, so it is asked for by name.
	if (dxvk.requestDeviceExtensions) {
		const char* const extensions[] = { VK_KHR_PUSH_DESCRIPTOR_EXTENSION_NAME };
		if (FAILED(dxvk.requestDeviceExtensions(static_cast<uint32_t>(std::size(extensions)), extensions)))
			logger::warn("[ORG] DXVK rejected the request for {}", VK_KHR_PUSH_DESCRIPTOR_EXTENSION_NAME);
	}
	const DxvkOrgInteropBindingModelNegotiation negotiation{ DXVK_ORG_BINDING_MODEL_NEGOTIATION_VERSION, &NegotiateBindingModel, nullptr };
	if (FAILED(dxvk.setBindingModelCallback(&negotiation)))
		logger::warn("[ORG] DXVK rejected the render graph's binding model callback");
}

bool RenderGraphRuntime::Disable(std::string a_reason)
{
	disabledReason = std::move(a_reason);
	logger::info("[ORG] Render graph disabled: {}", disabledReason);
	return false;
}

bool RenderGraphRuntime::Initialize()
{
	const std::scoped_lock lock(ownerLock);
	if (attempted)
		return IsActive();
	attempted = true;
	if (!Requested())
		return Disable("CS_ORG=1 is not set");
	auto state = std::make_unique<Impl>();
	DxvkOrgInteropDeviceInfo info{};
	info.version = DXVK_ORG_INTEROP_VERSION;
	if (!ResolveGuestDevice(*state, info) || !AdoptGuestDevice(*state, info) || !MakeGraphHost(*state))
		return false;
	DxvkExports::Get().setDeviceTeardownCallback(&Impl::OnDxvkTeardown, nullptr);
	StartShaderCompiler(*state);
	impl = std::move(state);
	RenderGraph::Programs::InstallEnvironment();
	logger::info("[ORG] Render graph active on DXVK's Vulkan device");
	return true;
}

bool RenderGraphRuntime::ResolveGuestDevice(Impl& a_state, DxvkOrgInteropDeviceInfo& a_info)
{
	const auto& dxvk = DxvkExports::Get();
	if (!dxvk.Loaded())
		return Disable("the game does not run on the bundled DXVK");
	if (const auto missing = dxvk.Missing(); !missing.empty())
		return Disable(fmt::format("the DXVK build lacks exports the render graph needs ({})", missing));
	a_state.d3d11Device = globals::d3d::device;
	a_state.streamThread = std::this_thread::get_id();
	if (!a_state.d3d11Device)
		return Disable("there is no D3D11 device");
	// Resting layouts keep imported images in DXVK's own layouts instead of GENERAL, which keeps compression on AMD's Windows driver.
	// They need external home states too.
	if (FAILED(dxvk.setInteropOptions(a_state.d3d11Device, DXVK_ORG_INTEROP_RESTING_LAYOUTS)))
		return Disable("DXVK rejected resting layouts for imported images (dxvkSetInteropOptions)");
	if (FAILED(dxvk.getInteropDeviceInfo(a_state.d3d11Device, &a_info)))
		return Disable("DXVK could not describe its Vulkan device");
	const auto* bufferFeatures = FindFeatures<VkPhysicalDeviceDescriptorBufferFeaturesEXT>(a_info.enabledFeatures, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DESCRIPTOR_BUFFER_FEATURES_EXT);
	const bool onBuffers = HasExtension(a_info, VK_EXT_DESCRIPTOR_BUFFER_EXTENSION_NAME) && bufferFeatures && bufferFeatures->descriptorBuffer;
	logger::info("[ORG] DXVK's device: {} extensions; {} requested features granted, {} denied; binding model: {}", a_info.enabledExtensionCount,
		a_info.grantedFeatureCount, a_info.deniedFeatureCount, onBuffers ? "descriptor buffer" : "descriptor sets");
	return true;
}

bool RenderGraphRuntime::AdoptGuestDevice(Impl& a_state, const DxvkOrgInteropDeviceInfo& a_info)
{
	rhi::vulkan::AdoptedVulkanDeviceInfo adopt{};
	adopt.getInstanceProcAddr = a_info.getInstanceProcAddr;
	adopt.instance = a_info.instance;
	adopt.instanceApiVersion = a_info.instanceApiVersion;
	adopt.physicalDevice = a_info.physicalDevice;
	adopt.device = a_info.device;
	adopt.enabledDeviceExtensions = a_info.enabledExtensions;
	adopt.enabledDeviceExtensionCount = a_info.enabledExtensionCount;
	// Whether VK_EXT_debug_utils is on, so that BasicRHI names objects and labels passes only then.
	adopt.enabledInstanceExtensions = a_info.enabledInstanceExtensions;
	adopt.enabledInstanceExtensionCount = a_info.enabledInstanceExtensionCount;
	adopt.enabledFeatureChain = a_info.enabledFeatures;
	// Exactly what the negotiation evaluated (GraphBindingRequirements).
	adopt.bindingRequirements = GraphBindingRequirements(a_info.getInstanceProcAddr, a_info.instance, a_info.physicalDevice);
	// The compute and copy kinds alias the graphics queue: their work then stays in DXVK's stream.
	adopt.queues[0] = { a_info.graphicsQueue, a_info.graphicsQueueFamily, a_info.graphicsQueueIndex };
	wchar_t stream[2]{};
	const bool declined = ::GetEnvironmentVariableW(L"CS_ORG_STREAM", stream, 2) == 1 && stream[0] == L'0';
	a_state.inStream = !declined && a_state.MakeStreamPoint(a_info);
	logger::info("[ORG] Epochs run {}", a_state.inStream ? "inside DXVK's command list" : "as submissions of their own");
	adopt.submissionHooks = { &a_state, &Impl::LockQueue, &Impl::UnlockQueue, &Impl::Submit };
	if (rhi::vulkan::AdoptVulkanDevice(adopt, *a_state.device) != rhi::Result::Ok || !*a_state.device)
		return Disable("BasicRHI could not adopt DXVK's Vulkan device");
	std::vector<std::string> missing;
	if ((*a_state.device)->MissingRequiredFeatures(rhi::DeviceRequirements{}, missing) != rhi::Result::Ok || !missing.empty())
		return Disable(fmt::format("the GPU or its driver lacks {}", missing.empty() ? std::string("a way to check its features") : fmt::format("{}", fmt::join(missing, ", "))));
	return true;
}

bool RenderGraphRuntime::MakeGraphHost(Impl& a_state)
{
	try {
		auto settings = org::runtime::GetOpenRenderGraphSettings();
		settings.useAsyncCompute = false;
		// Timing marks and counters around every pass. CS's profiler reads them; CSX has no reader, and they cost more than small passes do.
		wchar_t statistics[2]{};
		const bool passStatistics = ::GetEnvironmentVariableW(L"CS_ORG_PASS_STATISTICS", statistics, 2) == 1 && statistics[0] == L'1';
		settings.collectPassStatistics = passStatistics;
		settings.collectPipelineStatistics = false;
		settings.passOrder = org::runtime::PassOrder::ByLevel;
		org::runtime::SetOpenRenderGraphSettings(settings);

		a_state.orgRuntime = org::Runtime::Create({ .device = a_state.device->Get(),
			.backend = rhi::Backend::Vulkan,
			.slots = kRunCapacity,
			.tasks = RenderGraph::Frame::OrgTaskService(),
			.onError = [](std::string_view a_error) { logger::error("[ORG] {}", a_error); } });
		if (!a_state.orgRuntime)
			return Disable("OpenRenderGraph made no runtime");

		org::GraphHost::Desc desc{};
		desc.runtime = a_state.orgRuntime;
		// Barriers order the graph against DXVK's work before and after each epoch on the shared queue.
		desc.queueBoundary = { .entry = true, .exit = true };
		desc.framesInFlight = kGameFramesInFlight;
		// DXVK's imported images go back to their home layouts after each epoch.
		desc.externalHomeStates = true;
		// A run submits its copy's kept recording again while every pass's Revision holds. CS_ORG_REUSE=0 records each run anew.
		wchar_t reuse[2]{};
		desc.reuseRecordings = !(::GetEnvironmentVariableW(L"CS_ORG_REUSE", reuse, 2) == 1 && reuse[0] == L'0');
		logger::info("[ORG] Recordings are {}", desc.reuseRecordings ? "kept while nothing they depend on changes" : "made anew for each run");
		for (std::uint32_t segment = 0; segment < static_cast<std::uint32_t>(Segment::Count); ++segment)
			desc.epochOrder.push_back(segment);
		a_state.host = std::make_unique<org::GraphHost>(std::move(desc));
		// Passes that are recorded at execution need no external epoch then (RunGate's users).
		a_state.host->SetInlineAtExecution(!a_state.inStream);
		a_state.host->SetRetiredCallback([self = &a_state](std::uint64_t a_submissions) { self->retiredSubmissions.store(a_submissions, std::memory_order_release); });
		if (a_state.inStream) {
			if ((*a_state.device)->CreateTimeline(a_state.nativeTimelines, 0, "CS native timeline lookup") != rhi::Result::Ok || !a_state.nativeTimelines)
				return Disable("BasicRHI could not create a timeline on DXVK's Vulkan device");
			a_state.StartStream();
		}
	} catch (const std::exception& error) {
		return Disable(fmt::format("graph host creation failed: {}", error.what()));
	}
	return true;
}

void RenderGraphRuntime::StartShaderCompiler(Impl& a_state)
{
	// Load DXC from beside the DXVK DLLs, not by name. Another dxcompiler.dll without SPIR-V may already be loaded.
	wchar_t dxvkPath[MAX_PATH]{};
	std::filesystem::path compilerDirectory;
	if (::GetModuleFileNameW(::GetModuleHandleW(L"dxvk_d3d11.dll"), dxvkPath, MAX_PATH))
		compilerDirectory = std::filesystem::path(dxvkPath).parent_path();
	a_state.shaderCompiler = std::make_unique<org::services::ShaderCompiler>(std::filesystem::path{ L"Data/ShaderCache/RenderGraph" }, compilerDirectory);
	logger::info("[ORG] Runtime SPIR-V compilation {}", a_state.shaderCompiler->Available() ? "available" : "unavailable (no dxcompiler.dll beside the DXVK DLLs)");
	if (!a_state.shaderCompiler->Available())
		a_state.shaderCompiler.reset();
}

org::services::ShaderCompiler* RenderGraphRuntime::ShaderCompiler() { return impl ? impl->shaderCompiler.get() : nullptr; }

std::shared_ptr<const void> RenderGraphRuntime::DeviceOwner() const
{
	return IsActive() ? impl->device : nullptr;
}

void RenderGraphRuntime::ReleaseAfterGpu(std::shared_ptr<const void> a_owner)
{
	if (IsActive())
		impl->releases.emplace_back(impl->host->SubmissionsMade(), std::move(a_owner));
}

void RenderGraphRuntime::ReleaseAtShutdown(std::function<void()> a_release)
{
	if (IsActive())
		impl->shutdownReleases.push_back(std::move(a_release));
}

bool RenderGraphRuntime::ExecuteEpoch(Segment a_segment, const std::function<void(org::RenderGraph&)>& a_commit)
{
	const std::scoped_lock lock(ownerLock);
	if (!IsActive())
		return false;
	MoveOwnerThread();
	try {
		if (impl->inStream) {
			impl->host->SubmitEpoch(static_cast<std::uint32_t>(a_segment), a_commit);
			if (!impl->EmitEpoch(impl->host->TakeExternalExecution()))
				throw std::runtime_error("DXVK took no commands for it");
		} else {
			impl->host->ExecuteFrame(nullptr, a_commit, static_cast<std::uint32_t>(a_segment));
		}
	} catch (const std::exception& error) {
		logger::error("[ORG] Epoch {} failed: {}", static_cast<std::uint32_t>(a_segment), error.what());
		Shutdown();
		return false;
	}
	if (const auto failure = impl->streamFailure.load(std::memory_order_acquire); failure != VK_SUCCESS) {
		logger::error("[ORG] DXVK failed to submit render graph work (VkResult {})", static_cast<int>(failure));
		Shutdown();
		return false;
	}
	return true;
}

void RenderGraphRuntime::FinishSetup()
{
	if (!IsActive())
		return;
	SharedConstants::Make();
	RenderGraph::Programs::JoinSetup("the end of setup");
}

void RenderGraphRuntime::MoveOwnerThread()
{
	const auto self = std::this_thread::get_id();
	if (impl->streamThread.exchange(self, std::memory_order_relaxed) == self)
		return;
	impl->host->SetOwnerThread();
	if (auto* uploads = impl->host->Uploads())
		uploads->SetOwnerThread();
}

void RenderGraphRuntime::SealPresented()
{
	const std::scoped_lock lock(ownerLock);
	if (!IsActive())
		return;
	MoveOwnerThread();
	RenderGraph::Programs::Collect();
	try {
		if (impl->inStream)
			impl->PaceFrame();
		impl->host->SealSubmitted();
		std::erase_if(impl->releases, [retired = impl->retiredSubmissions.load(std::memory_order_acquire)](const auto& a_release) { return a_release.first <= retired; });
	} catch (const std::exception& error) {
		logger::error("[ORG] The frame could not be closed: {}", error.what());
		Shutdown();
	}
}

bool RenderGraphRuntime::DescribeResource(IUnknown* a_object, DxvkOrgInteropResourceInfo& a_info)
{
	a_info.version = DXVK_ORG_INTEROP_VERSION;
	return IsActive() && a_object && SUCCEEDED(DxvkExports::Get().getInteropResourceInfo(impl->d3d11Device, a_object, &a_info));
}

void RenderGraphRuntime::Shutdown()
{
	const std::scoped_lock lock(ownerLock);
	if (!impl)
		return;
	// Its builds use the device and the compiler.
	RenderGraph::Programs::Stop();
	auto state = std::move(impl);
	disabledReason = "shut down";
	for (const auto& release : state->shutdownReleases)
		release();
	DxvkExports::Get().setDeviceTeardownCallback(nullptr, nullptr);
	// Graph work in DXVK's stream must reach the queue before the host waits on its timelines.
	// If DXVK dropped it the wait would never end, so leak the graph as at process exit.
	bool reachedQueue = state->WaitForStreamSubmissions(std::chrono::seconds(5));
	if (reachedQueue && state->streamPointValue) {
		if (!state->deviceEnding)
			globals::d3d::context->Flush();
		reachedQueue = state->WaitForStreamPoint(state->streamPointValue, std::chrono::seconds(5));
	}
	if (!reachedQueue) {
		logger::warn("[ORG] Queued render graph submissions never reached the queue; leaking the graph");
		rhi::vulkan::abandon_device(state->device->Get());
		(void)state.release();
		return;
	}
	try {
		const auto runs = state->host->TakeAsyncStats();
		logger::info("[ORG] Kept recordings: submitted again {} times, made {} times; {} recordings could not be kept, {} runs found no free copy",
			runs.liveReused, runs.liveKept, runs.liveUnkeepable, runs.liveSpilled);
		// Waits only for the graph's own timelines, then releases every graph object.
		state->host.reset();
		state->releases.clear();
		state->orgRuntime.reset();
		state->nativeTimelines.Reset();
		if (state->streamPoint)
			state->destroySemaphore(state->vkDevice, state->streamPoint, nullptr);
	} catch (const std::exception& error) {
		logger::error("[ORG] Render graph shutdown failed: {}", error.what());
	}
	logger::info("[ORG] Render graph shut down");
}

void RenderGraphRuntime::Impl::OnDxvkTeardown(void*, VkDevice)
{
	logger::info("[ORG] DXVK is destroying its device; retiring the render graph first");
	auto& runtime = RenderGraphRuntime::Get();
	{
		const std::scoped_lock lock(runtime.ownerLock);
		if (runtime.impl)
			runtime.impl->deviceEnding = true;
	}
	runtime.Shutdown();
}
#else
#	include "RenderGraph/RenderGraphRuntime.h"

struct RenderGraphRuntime::Impl
{
};
RenderGraphRuntime::RenderGraphRuntime() = default;
RenderGraphRuntime::~RenderGraphRuntime() = default;
RenderGraphRuntime& RenderGraphRuntime::Get()
{
	static RenderGraphRuntime runtime;
	return runtime;
}
bool RenderGraphRuntime::Requested() { return false; }
void RenderGraphRuntime::RequestDeviceFeatures() {}
bool RenderGraphRuntime::Initialize() { return false; }
void RenderGraphRuntime::FinishSetup() {}
void RenderGraphRuntime::Shutdown() {}
bool RenderGraphRuntime::IsActive() const { return false; }
const std::string& RenderGraphRuntime::GetDisabledReason() const { return disabledReason; }
org::GraphHost* RenderGraphRuntime::Host() { return nullptr; }
std::shared_ptr<const void> RenderGraphRuntime::DeviceOwner() const { return nullptr; }
bool RenderGraphRuntime::ExecuteEpoch(Segment, const std::function<void(org::RenderGraph&)>&) { return false; }
void RenderGraphRuntime::ReleaseAfterGpu(std::shared_ptr<const void>) {}
void RenderGraphRuntime::ReleaseAtShutdown(std::function<void()>) {}
org::services::ShaderCompiler* RenderGraphRuntime::ShaderCompiler() { return nullptr; }
void RenderGraphRuntime::SealPresented() {}
bool RenderGraphRuntime::DescribeResource(IUnknown*, DxvkOrgInteropResourceInfo&) { return false; }
#endif
