#pragma once

#include "RenderGraph/RenderGraphRuntime.h"
#include "RenderGraph/ShaderBindings.h"

#include <RenderPasses/Base/TypedRenderGraphPass.h>

#include <memory>

namespace org
{
	class RecordingContext;
	class RenderGraph;
	class RenderPass;
}

/**
 * @brief CSX's shared constant buffers for graph passes, with the bytes D3D11 passes see at the same point of the frame.
 *
 * Covers the engine's FrameBuffer (PerFrame, b12) and CSX's SharedData (b5), FeatureData (b6) and Permutation (b4).
 * An epoch's commit writes the values into a latch, and the epoch's first pass copies them into buffers of its segment. So a
 * recording kept across frames still reads this frame's values. Unlike a LATCH entry these keep cbuffer packing.
 *
 * Ported from Community Shaders (branch rtgi-vulkan, GPL-3.0). An epoch of CSX runs at one place in the frame, so a segment has one
 * upload point where CS has one per step. Without the buffers Ready stays false and the features that need them stay on D3D11.
 *
 * A segment that uses them calls Register in PrepareForBuild, puts MakeUploadPass before its passes, and calls Commit in its
 * epoch's commit. Render thread, except Declare and Index.
 */
namespace SharedConstants
{
	using Segment = RenderGraphRuntime::Segment;

	/** @brief The four handles of a SHARED entry, in its order. */
	struct Handles
	{
		ShaderBindings::Handle frameBuffer = 0, sharedData = 0, featureData = 0, permutation = 0;
	};

	struct Bindings
	{
		org::DeclaredViewToken frameBuffer, sharedData, featureData, permutation;
	};

	/** @brief At the end of setup, once State has sized FeatureData. Makes the buffers and the latches, or logs why not. */
	void Make();

	bool Ready();

	void Register(org::RenderGraph& a_graph, Segment a_segment);

	/** @brief The pass that copies the run's latched values into the segment's buffers. */
	std::shared_ptr<org::RenderPass> MakeUploadPass(Segment a_segment);

	/** @brief In the Declare of a pass of a_segment. */
	Bindings Declare(org::PassBuilder& a_builder, Segment a_segment);

	/** @brief Record time. */
	Handles Index(const org::RecordingContext& a_recording, const Bindings& a_bindings);

	/** @brief Writes the values D3D11 would read now. Inside an epoch's commit. */
	void Commit(Segment a_segment);
}
