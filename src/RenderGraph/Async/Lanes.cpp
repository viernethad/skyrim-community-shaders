#ifdef CSX_RENDER_GRAPH_ENABLED
#	include "RenderGraph/Async/Lanes.h"

#	include <ORGModuleServices/Async/SchedulerTaskService.h>

namespace RenderGraph::Frame
{
	Executor& SharedExecutor()
	{
		static auto* executor = [] {
			Executor::Desc desc;
			desc.workers = std::clamp(Executor::ProcessCpus() / 2, 2u, 4u);
			desc.namePrefix = "CS";
			return new Executor(std::move(desc));
		}();
		return *executor;
	}

	std::shared_ptr<org::runtime::ITaskService> OrgTaskService()
	{
		static auto* service = new std::shared_ptr<org::runtime::ITaskService>(org::async::CreateSchedulerTaskService(SharedExecutor(),
			{ [](std::string_view a_error) { logger::error("[ORG] {}", a_error); } }));
		return *service;
	}
}
#endif
