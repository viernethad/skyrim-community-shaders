#pragma once

#include <Render/OwnedDescriptorBinding.h>
#include <Render/ShaderBindings.h>

/**
 * @brief The C++ side of dual-target shaders (package/Shaders/Common/OrgResources.hlsli). The push block helpers are ORG's
 * (Render/ShaderBindings.h). Ported from Community Shaders (branch rtgi-vulkan, GPL-3.0) with its samplers only.
 *
 * Under ORG a shader reads its resources through handles in its push block. A pass mirrors that block in a struct, in the
 * shader's list order, and pushes it at record time. Per-frame values go in a LATCH entry, so the recording does not depend
 * on them.
 */
namespace ShaderBindings
{
	using Handle = org::shader_bindings::Handle;
	using org::shader_bindings::Words;
	using Latch = org::shader_bindings::Latch;
	using org::shader_bindings::LatchOf;
	using org::shader_bindings::Data;
	using org::shader_bindings::SamplerDescOf;
	using org::shader_bindings::SamplerPreset;

	/** @brief As Sampler, for a description of the caller's. */
	org::OwnedDescriptorBinding CreateSampler(const rhi::SamplerDesc& a_desc);

	/** @brief A sampler in the descriptor heap, or an empty binding, logged. Render thread, with the runtime active. Release it at shutdown. */
	org::OwnedDescriptorBinding Sampler(SamplerPreset a_preset);
}
