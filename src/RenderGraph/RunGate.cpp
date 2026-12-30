#ifdef CSX_RENDER_GRAPH_ENABLED
// volk must precede every Vulkan header in this translation unit.
#	include <rhi_interop_vulkan.h>

#	include "RenderGraph/RenderGraphRuntime.h"
#	include "RenderGraph/RunGate.h"

#	include <OpenRenderGraph/Host/HostAccess.h>
#	include <Render/LatchBlock.h>
#	include <Render/RunRef.h>

namespace RenderGraph
{
	std::shared_ptr<RunGate> RunGate::Create(std::string_view a_name, std::uint32_t a_entries)
	{
		std::string error;
		auto gate = org::RunGate::Create<RunGate>(a_name, a_entries, &error);
		if (!gate)
			logger::error("[ORG] Run gate {} could not be made ({})", a_name, error);
		return gate;
	}

	org::RunRef RunGate::Current()
	{
		return org::host::CurrentRun(*RenderGraphRuntime::Get().Host());
	}

	void RunGate::Dispatch(org::RecordingContext& a_recording, const ComputeProgram& a_program, std::span<const std::uint32_t> a_constants, std::uint32_t a_entry) const
	{
		if (a_entry < Entries())
			a_program.DispatchIndirect(a_recording, a_constants, Latch(), Offset(a_entry));
	}
}
#endif
