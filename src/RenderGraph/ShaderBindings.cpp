#ifdef CSX_RENDER_GRAPH_ENABLED
// volk must precede every Vulkan header in this translation unit.
#	include <rhi_interop_vulkan.h>

#	include "RenderGraph/RenderGraphRuntime.h"
#	include "RenderGraph/ShaderBindings.h"

#	include <OpenRenderGraph/Host/HostAccess.h>
#	include <OpenRenderGraph/Runtime.h>
#	include <Render/Runtime/IDescriptorService.h>

namespace ShaderBindings
{
	org::OwnedDescriptorBinding Sampler(SamplerPreset a_preset)
	{
		auto& runtime = RenderGraphRuntime::Get();
		if (!runtime.IsActive())
			return {};
		try {
			const auto service = org::host::GetRuntime(*runtime.Host()).Descriptors();
			return service ? service->CreateOwnedSampler(runtime.DeviceOwner(), SamplerDescOf(a_preset)) : org::OwnedDescriptorBinding{};
		} catch (const std::exception& e) {
			logger::error("[ORG] A sampler could not be created: {}", e.what());
			return {};
		}
	}
}
#endif
