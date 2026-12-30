#ifdef CSX_RENDER_GRAPH_ENABLED
// volk must precede every Vulkan header in this translation unit.
#	include <rhi_interop_vulkan.h>

#	include "RenderGraph/ProgramService.h"
#	include "RenderGraph/RenderGraphRuntime.h"

#	include <ORGModuleServices/PipelineRegistry.h>
#	include <ORGModuleServices/Programs/ProgramBuild.h>

namespace RenderGraph::Programs
{
	void InstallEnvironment()
	{
		org::services::ProgramEnvironment environment;
		environment.shaderRoot = "Data/Shaders";
		environment.compiler = [] { return RenderGraphRuntime::Get().ShaderCompiler(); };
		environment.registry = [] {
			// Never destroyed: programs may outlive the graph while the process tears down.
			static auto* registry = new org::services::PipelineRegistry;
			return registry;
		};
		// Dual-target shaders take their bindless declarations.
		environment.requestDefines = [] { return org::services::ProgramDefines{ { L"CS_ORG_BINDLESS", L"1" } }; };
		environment.debugInfo = [] { return false; };
		environment.log = [](org::services::ProgramLogLevel a_level, std::string_view a_message) {
			switch (a_level) {
			case org::services::ProgramLogLevel::Info:
				logger::info("[ORG] {}", a_message);
				break;
			case org::services::ProgramLogLevel::Warning:
				logger::warn("[ORG] {}", a_message);
				break;
			case org::services::ProgramLogLevel::Error:
				logger::error("[ORG] {}", a_message);
				break;
			}
		};
		org::services::SetProgramEnvironment(std::move(environment));
	}

	std::shared_ptr<const ComputeProgram> Load(const ComputeProgram::Desc& a_desc)
	{
		auto& runtime = RenderGraphRuntime::Get();
		return runtime.IsActive() && runtime.ShaderCompiler() ? ComputeProgram::Load(runtime.Device(), a_desc) : nullptr;
	}
}
#endif
