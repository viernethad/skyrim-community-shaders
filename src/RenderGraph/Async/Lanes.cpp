#ifdef CSX_RENDER_GRAPH_ENABLED
#	include "RenderGraph/Async/Lanes.h"

#	include <ORGModuleServices/Async/SchedulerTaskService.h>

namespace RenderGraph::Frame
{
	std::shared_ptr<org::runtime::ITaskService> OrgTaskService()
	{
		static auto* service = [] {
			org::async::TbbScheduler::Desc desc;
			desc.workers = 2;
			desc.namePrefix = "CS";
			auto* scheduler = new org::async::TbbScheduler(std::move(desc));
			return new std::shared_ptr<org::runtime::ITaskService>(org::async::CreateSchedulerTaskService(*scheduler,
				{ [](std::string_view a_error) { logger::error("[ORG] {}", a_error); } }));
		}();
		return *service;
	}
}
#endif
