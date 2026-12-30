#pragma once

#include "RenderGraph/ComputeProgram.h"

#include <ORGModuleServices/Programs/ProgramService.h>

#include <string_view>

/**
 * @brief CS's program service: OMS's org::services::ProgramService on the shared executor. Graph programs are built here, several
 * at once, and never on the render thread. Ported from Community Shaders (branch rtgi-vulkan, GPL-3.0) for compute programs.
 *
 * CS starts a frame revision only once its programs are built, and a failed build stops the game. CSX has no frame revisions yet:
 * a feature asks its program whether it is Ready and stays on D3D11 until then, and for good when the build failed.
 */
namespace RenderGraph::Programs
{
	/** @brief Render thread, once, before any program loads: Data/Shaders, the runtime's compiler and its pipeline registry. */
	void InstallEnvironment();

	/** @brief A queued program. Copy it freely, and read it only once it is Ready. */
	using Compute = org::services::FixedProgram<ComputeProgram>;

	/** @brief Render thread. Queues a_desc's build. a_owner names the feature in the logs. An empty handle without the graph or a compiler. */
	Compute Queue(std::string_view a_owner, ComputeProgram::Desc a_desc);

	/** @brief Render thread, once at the end of setup: waits for the programs that setup queued. */
	void JoinSetup(std::string_view a_point);

	/** @brief Render thread, once a frame: logs the builds that failed. */
	void Collect();

	/** @brief Drops queued builds and waits for running ones, before the device goes. */
	void Stop();
}
