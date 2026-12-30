#pragma once

#ifdef CSX_RENDER_GRAPH_ENABLED
#	include <ORGModuleServices/Async/TbbScheduler.h>
#endif

#include <memory>

namespace org::runtime
{
	class ITaskService;
}

namespace RenderGraph::Frame
{
#ifdef CSX_RENDER_GRAPH_ENABLED
	using Executor = org::async::TbbScheduler;

	/**
	 * @brief The one executor of the graph's work: OMS's oneTBB scheduler. Made on first use and never destroyed, because joining
	 * threads in a DLL's static destruction is unreliable.
	 *
	 * Ported from Community Shaders (branch rtgi-vulkan, GPL-3.0). At most four workers here, since Skyrim VR and CSX's shader
	 * compiler need the other CPUs. CS shares its executor with the engine's job lists instead.
	 */
	Executor& SharedExecutor();
#endif

	/** @brief ORG's task service (org::Runtime::Desc::tasks) over the shared executor, so ORG starts no threads of its own. */
	std::shared_ptr<org::runtime::ITaskService> OrgTaskService();
}
