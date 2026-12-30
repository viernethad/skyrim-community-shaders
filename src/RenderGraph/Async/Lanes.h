#pragma once

#include <memory>

namespace org::runtime
{
	class ITaskService;
}

namespace RenderGraph::Frame
{
	/**
	 * @brief ORG's task service (org::Runtime::Desc::tasks) over OMS's oneTBB scheduler, so ORG starts no threads of its own.
	 * Made on first use and never destroyed, because joining threads in a DLL's static destruction is unreliable.
	 *
	 * Ported from Community Shaders (branch rtgi-vulkan, GPL-3.0). Two workers here: the graph's passes are few, and Skyrim VR
	 * and CSX's shader compiler need the other CPUs. CS shares one scheduler with the engine's job lists instead.
	 */
	std::shared_ptr<org::runtime::ITaskService> OrgTaskService();
}
