#pragma once

#include "RenderGraph/ComputeProgram.h"

/**
 * @brief The environment of OMS's programs, ported from Community Shaders (branch rtgi-vulkan, GPL-3.0). CS's service, which
 * builds programs on a pool, is not ported yet: Load builds on the calling thread, so call it at setup.
 */
namespace RenderGraph::Programs
{
	/** @brief Render thread, once, before any program loads: Data/Shaders, the runtime's compiler and its pipeline registry. */
	void InstallEnvironment();

	/** @brief Builds a_desc on the calling thread. Null, logged, when it failed or the graph has no compiler. */
	std::shared_ptr<const ComputeProgram> Load(const ComputeProgram::Desc& a_desc);
}
