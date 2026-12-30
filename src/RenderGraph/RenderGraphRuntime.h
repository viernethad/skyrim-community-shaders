#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>

struct DxvkOrgInteropResourceInfo;

namespace org
{
	class GraphHost;
	class RenderGraph;
}

namespace org::services
{
	class ShaderCompiler;
}

namespace rhi
{
	class Device;
}

/**
 * @brief The render graph (Panthuncia's OpenRenderGraph) on the Vulkan device that DXVK renders the game with.
 *
 * Ported from RenderGraphRuntime in Community Shaders (branch rtgi-vulkan, GPL-3.0), its "guest" mode: DXVK stays the game's
 * D3D11, and each epoch of the graph is submitted at its place among the D3D11 commands. Differences for CSX and VR:
 * - Optional and off by default (CS_ORG=1 turns it on). A failure turns the graph off and the game goes on in D3D11, where CS stops the game.
 * - Epochs run on the render thread with the graphics queue alone. CS's submission thread, compute and copy queues and build
 *   manager are not ported yet, nor are the epochs of its Drawcall Limit Fix.
 */
class RenderGraphRuntime
{
public:
	/** @brief The epochs, in frame order: each is a graph of its own that runs at one place in the frame. */
	enum class Segment : std::uint32_t
	{
		TerrainShadows,      // ORGTerrainShadows, in the feature's EarlyPrepass
		Skylighting,         // ORGSkylighting, in the feature's Prepass
		ImageBasedLighting,  // ORGIBL, in the feature's Prepass
		ScreenSpaceShadows,  // ORGScreenSpaceShadows, in the feature's Prepass
		ScreenSpaceGI,       // ORGScreenSpaceGI, in ScreenSpaceGI::DrawSSGI
		// ORGDynamicCubemaps, in Deferred's composite: a frame runs one task of the feature's cycle.
		DynamicCubemapsCapture,
		DynamicCubemapsInfer,
		DynamicCubemapsIrradiance,
		DynamicCubemapsCompress,
		SelfTest,            // RenderGraph::Testing::GraphSelfTest, before Present
		Count
	};

	static RenderGraphRuntime& Get();

	/** @brief Whether the player asked for the graph. */
	static bool Requested();

	/** @brief Asks DXVK for the device features the graph needs. After dxvk_d3d11.dll is loaded, before the game creates its device. */
	static void RequestDeviceFeatures();

	/** @brief Adopts DXVK's Vulkan device and makes the graph host. Render thread, once the D3D11 device exists. Tries once. */
	bool Initialize();

	/** @brief Render thread, once every feature has set up: waits for the programs they queued (ProgramService.h). */
	void FinishSetup();

	/** @brief Waits for the graph's work and releases it. DXVK calls it before it destroys its device. */
	void Shutdown();

	bool IsActive() const;
	const std::string& GetDisabledReason() const;

	/** @brief The graph host, to add extensions to, or null while the graph is off. */
	org::GraphHost* Host();
	rhi::Device Device();
	/** @brief Keeps the device's wrapper alive for objects made from it. Null while the graph is off. */
	std::shared_ptr<const void> DeviceOwner() const;
	/** @brief The runtime shader compiler (DXC beside the DXVK DLLs), or null. */
	org::services::ShaderCompiler* ShaderCompiler();

	/**
	 * @brief Runs an epoch at this place among the D3D11 commands. Render thread. False when it did not run.
	 * @param a_commit Writes the run's values (latches, gates) before its passes are prepared.
	 */
	bool ExecuteEpoch(Segment a_segment, const std::function<void(org::RenderGraph&)>& a_commit = {});

	/** @brief Render thread. Keeps a_owner until the GPU has finished every epoch submitted so far. */
	void ReleaseAfterGpu(std::shared_ptr<const void> a_owner);

	/** @brief Closes the graph's frame. Render thread, once per Present. */
	void SealPresented();

	/** @brief Render thread, while the graph is active. Shutdown calls a_release first, so that a feature lets go of its graph objects. */
	void ReleaseAtShutdown(std::function<void()> a_release);

	/** @brief Describes a D3D11 resource's Vulkan object, which DXVK keeps in place from then on. */
	bool DescribeResource(IUnknown* a_object, DxvkOrgInteropResourceInfo& a_info);

private:
	struct Impl;

	RenderGraphRuntime();
	~RenderGraphRuntime();

	bool Disable(std::string a_reason);
	bool ResolveGuestDevice(Impl& a_state, struct DxvkOrgInteropDeviceInfo& a_info);
	bool AdoptGuestDevice(Impl& a_state, const struct DxvkOrgInteropDeviceInfo& a_info);
	bool MakeGraphHost(Impl& a_state);
	void StartShaderCompiler(Impl& a_state);

	/**
	 * @brief Makes the calling thread the owner of the host and of DXVK's stream. Skyrim sets up, loads and renders on different
	 * threads, one after the other.
	 */
	void MoveOwnerThread();

	std::recursive_mutex ownerLock;
	std::unique_ptr<Impl> impl;
	std::string disabledReason;
	bool attempted = false;
};
