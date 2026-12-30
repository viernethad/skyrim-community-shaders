#ifdef CSX_RENDER_GRAPH_ENABLED
// volk must precede every Vulkan header in this translation unit.
#	include <rhi_interop_vulkan.h>

#	include "RenderGraph/Async/Lanes.h"
#	include "RenderGraph/ProgramService.h"
#	include "RenderGraph/RenderGraphRuntime.h"

#	include <ORGModuleServices/PipelineRegistry.h>
#	include <ORGModuleServices/Programs/ProgramBuild.h>
#	include <OpenRenderGraph/GraphHost.h>

#	include <atomic>

namespace RenderGraph::Programs
{
	namespace
	{
		std::atomic<org::services::ProgramService*> madeService{ nullptr };

		bool Available()
		{
			auto& runtime = RenderGraphRuntime::Get();
			return runtime.IsActive() && runtime.ShaderCompiler();
		}

		org::services::ProgramService& Service()
		{
			// Never destroyed: Stop stops it before the device goes.
			static auto* service = [] {
				auto* made = new org::services::ProgramService({
					.scheduler = &Frame::SharedExecutor(),
					.laneName = "CS programs",
					.host = [] { return static_cast<const org::GraphHost*>(RenderGraphRuntime::Get().Host()); },
					.available = [] { return Available(); },
					.onError = [](std::string_view a_error) { logger::error("[ORG] Programs: {}", a_error); },
				});
				madeService.store(made, std::memory_order_release);
				return made;
			}();
			return *service;
		}
	}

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

	Compute Queue(std::string_view a_owner, ComputeProgram::Desc a_desc)
	{
		return Available() ? Service().Queue(a_owner, std::move(a_desc)) : Compute{};
	}

	void JoinSetup(std::string_view a_point)
	{
		if (auto* service = madeService.load(std::memory_order_acquire))
			service->JoinSetup(a_point);
	}

	void Collect()
	{
		if (auto* service = madeService.load(std::memory_order_acquire))
			(void)service->Collect();
	}

	void Stop()
	{
		if (auto* service = madeService.load(std::memory_order_acquire))
			service->Stop(), (void)service->Collect();
	}
}
#endif
