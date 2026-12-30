#pragma once

#include <cstdint>
#include <vector>

namespace RenderGraph
{
	/**
	 * @brief A pass's Revision when its recording depends on immutable objects alone. While it stays the same, the host submits the
	 * recording it kept. Values that change per frame belong in a latch or a gate, never here.
	 * Ported from Community Shaders (FrameAnchors::RevisionOf, branch rtgi-vulkan, GPL-3.0).
	 */
	template <class... T>
	void RevisionOf(std::vector<std::uint64_t>& a_out, const T*... a_objects)
	{
		(a_out.push_back(reinterpret_cast<std::uintptr_t>(a_objects)), ...);
	}
}
